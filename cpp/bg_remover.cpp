#include "bg_remover.h"
#include "image_ops.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <vector>

namespace pictools {

namespace {

// ============================================================================
// Step 1: CIE Lab Color Space & Texture / Edge Density Maps
// ============================================================================

struct LabColor {
    float L = 0.0f; // 0..100
    float a = 0.0f; // green..red (~ -128..+127)
    float b = 0.0f; // blue..yellow (~ -128..+127)
};

struct LabCluster {
    LabColor mean;
    float weight = 0.0f;
};

inline float srgbToLinear(uint8_t c) {
    float v = static_cast<float>(c) / 255.0f;
    return (v <= 0.04045f) ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

inline float labF(float t) {
    return (t > 0.008856f) ? std::cbrtf(t) : (7.787f * t + 16.0f / 116.0f);
}

/**
 * Converts an 8-bit sRGB pixel into CIE L*a*b* (D65 illuminant) so chroma (a*, b*)
 * can be weighted independently of luminance (L*) for shadow-aware comparison.
 */
LabColor rgbToLab(uint8_t r, uint8_t g, uint8_t b) {
    float rl = srgbToLinear(r);
    float gl = srgbToLinear(g);
    float bl = srgbToLinear(b);

    float X = (0.4124564f * rl + 0.3575761f * gl + 0.1804375f * bl) / 0.95047f;
    float Y = (0.2126729f * rl + 0.7151522f * gl + 0.0721750f * bl) / 1.00000f;
    float Z = (0.0193339f * rl + 0.1191920f * gl + 0.9503041f * bl) / 1.08883f;

    float fx = labF(X);
    float fy = labF(Y);
    float fz = labF(Z);

    LabColor out;
    out.L = 116.0f * fy - 16.0f;
    out.a = 500.0f * (fx - fy);
    out.b = 200.0f * (fy - fz);
    return out;
}

/**
 * Shadow-aware Lab distance: emphasizes chroma (a*, b*) and downweights luminance
 * darkening (L_p < L_B) so darker shadowed wall areas stay close to the wall model.
 */
inline float labShadowAwareDistSq(const LabColor& p, const LabColor& bg) {
    float dL = p.L - bg.L;
    float da = p.a - bg.a;
    float db = p.b - bg.b;

    // If pixel is moderately darker than background, strongly downweight L* difference
    float lumWeight = (dL < 0.0f && bg.L > 20.0f && p.L >= bg.L * 0.28f) ? 0.22f : 0.65f;
    float wL = dL * lumWeight;
    float wa = da * 1.65f;
    float wb = db * 1.65f;
    return wL * wL + wa * wa + wb * wb;
}

inline float distSqRgb(const uint8_t* p1, const uint8_t* p2) {
    float dr = static_cast<float>(p1[0]) - static_cast<float>(p2[0]);
    float dg = static_cast<float>(p1[1]) - static_cast<float>(p2[1]);
    float db = static_cast<float>(p1[2]) - static_cast<float>(p2[2]);
    return dr * dr + dg * dg + db * db;
}

/**
 * Computes both per-pixel multi-channel Sobel edge magnitude and a 5x5 local
 * texture-density map. Smooth walls and cast shadows produce low texture density,
 * whereas clothing seams, collars, and fabric folds produce higher texture scores.
 */
void computeEdgeAndTextureMaps(
    const Image& img,
    std::vector<float>& outEdges,
    std::vector<float>& outTexture) {

    const int w = img.width;
    const int h = img.height;
    const size_t n = static_cast<size_t>(w) * h;
    outEdges.assign(n, 0.0f);
    outTexture.assign(n, 0.0f);

    for (int y = 1; y < h - 1; ++y) {
        for (int x = 1; x < w - 1; ++x) {
            float maxGrad = 0.0f;
            for (int c = 0; c < 3; ++c) {
                auto at = [&](int px, int py) -> float {
                    return static_cast<float>(img.data[(static_cast<size_t>(py) * w + px) * 4 + c]);
                };
                float gx = -at(x - 1, y - 1) + at(x + 1, y - 1)
                           -2.0f * at(x - 1, y) + 2.0f * at(x + 1, y)
                           -at(x - 1, y + 1) + at(x + 1, y + 1);
                float gy = -at(x - 1, y - 1) - 2.0f * at(x, y - 1) - at(x + 1, y - 1)
                           +at(x - 1, y + 1) + 2.0f * at(x, y + 1) + at(x + 1, y + 1);
                float g = std::sqrt(gx * gx + gy * gy) * 0.25f;
                if (g > maxGrad) maxGrad = g;
            }
            outEdges[static_cast<size_t>(y) * w + x] = maxGrad;
        }
    }

    // 5x5 local texture density: average gradient energy in neighborhood
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float sum = 0.0f;
            int cnt = 0;
            for (int dy = -2; dy <= 2; ++dy) {
                int ny = std::clamp(y + dy, 0, h - 1);
                for (int dx = -2; dx <= 2; ++dx) {
                    int nx = std::clamp(x + dx, 0, w - 1);
                    sum += outEdges[static_cast<size_t>(ny) * w + nx];
                    cnt++;
                }
            }
            outTexture[static_cast<size_t>(y) * w + x] = (cnt > 0) ? (sum / cnt) : 0.0f;
        }
    }
}

// ============================================================================
// Step 2: Shadow-Aware Entire-Border Background Modeling (CIE Lab K-Means)
// ============================================================================

struct BackgroundModel {
    std::vector<LabCluster> clusters;
    float baseSpread = 4.0f;
};

/**
 * Samples background colors along the entire image border (top, bottom, left,
 * and right strips), excluding pixels with high ML foreground confidence so a
 * shirt touching the bottom edge never pollutes the background clusters.
 * Clusters the samples with K-means (K=4) in CIE Lab space to capture wall
 * gradients and cast shadows.
 */
BackgroundModel estimateBorderBackgroundModel(
    const Image& workImg,
    const std::vector<LabColor>& labPixels,
    const std::vector<float>& mlProb,
    bool hasMlMask) {

    BackgroundModel model;
    const int w = workImg.width;
    const int h = workImg.height;
    const int borderThick = std::max(3, std::min(w, h) / 28);

    std::vector<LabColor> samples;
    samples.reserve(static_cast<size_t>(w + h) * borderThick * 2);

    auto collectBorder = [&](float mlCutoff) {
        samples.clear();
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                bool onBorder = (x < borderThick || x >= w - borderThick ||
                                 y < borderThick || y >= h - borderThick);
                if (!onBorder) continue;
                int i = y * w + x;
                if (hasMlMask && mlProb[i] > mlCutoff) continue;
                samples.push_back(labPixels[i]);
            }
        }
    };

    collectBorder(0.35f);
    if (samples.size() < 32) {
        collectBorder(0.75f);
    }
    if (samples.empty()) {
        collectBorder(1.1f);
    }
    if (samples.empty()) {
        model.clusters.push_back(LabCluster{{90.0f, 0.0f, 0.0f}, 1.0f});
        return model;
    }

    constexpr int K = 4;
    std::array<LabColor, K> centers;
    for (int k = 0; k < K; ++k) {
        centers[k] = samples[(samples.size() * static_cast<size_t>(k)) / K];
    }

    std::vector<int> assign(samples.size(), 0);
    for (int iter = 0; iter < 10; ++iter) {
        std::array<LabColor, K> sums{};
        std::array<int, K> counts{};
        for (size_t i = 0; i < samples.size(); ++i) {
            int bestK = 0;
            float bestD = labShadowAwareDistSq(samples[i], centers[0]);
            for (int k = 1; k < K; ++k) {
                float d = labShadowAwareDistSq(samples[i], centers[k]);
                if (d < bestD) {
                    bestD = d;
                    bestK = k;
                }
            }
            assign[i] = bestK;
            sums[bestK].L += samples[i].L;
            sums[bestK].a += samples[i].a;
            sums[bestK].b += samples[i].b;
            counts[bestK]++;
        }
        for (int k = 0; k < K; ++k) {
            if (counts[k] > 0) {
                float inv = 1.0f / static_cast<float>(counts[k]);
                centers[k].L = sums[k].L * inv;
                centers[k].a = sums[k].a * inv;
                centers[k].b = sums[k].b * inv;
            }
        }
    }

    std::array<int, K> counts{};
    std::vector<float> minDists(samples.size());
    for (size_t i = 0; i < samples.size(); ++i) {
        int k = assign[i];
        counts[k]++;
        minDists[i] = std::sqrt(labShadowAwareDistSq(samples[i], centers[k]));
    }

    for (int k = 0; k < K; ++k) {
        if (counts[k] > 0) {
            LabCluster cl;
            cl.mean = centers[k];
            cl.weight = static_cast<float>(counts[k]) / static_cast<float>(samples.size());
            model.clusters.push_back(cl);
        }
    }

    size_t q75 = (minDists.size() * 75) / 100;
    std::nth_element(minDists.begin(), minDists.begin() + q75, minDists.end());
    model.baseSpread = std::clamp(minDists[q75], 2.5f, 16.0f);
    return model;
}

/**
 * Computes minimum shadow-aware CIE Lab distance from a pixel to the major
 * border background clusters.
 */
float pixelLabBgDistance(const BackgroundModel& model, const LabColor& p, float& outChromaDist) {
    float bestSq = std::numeric_limits<float>::max();
    float bestChroma = 999.0f;

    for (const auto& cl : model.clusters) {
        if (cl.weight < 0.04f) continue;
        float dSq = labShadowAwareDistSq(p, cl.mean);
        if (dSq < bestSq) {
            bestSq = dSq;
            float da = p.a - cl.mean.a;
            float db = p.b - cl.mean.b;
            bestChroma = std::sqrt(da * da + db * db);
        }
    }
    if (bestSq == std::numeric_limits<float>::max()) {
        for (const auto& cl : model.clusters) {
            float dSq = labShadowAwareDistSq(p, cl.mean);
            if (dSq < bestSq) {
                bestSq = dSq;
                float da = p.a - cl.mean.a;
                float db = p.b - cl.mean.b;
                bestChroma = std::sqrt(da * da + db * db);
            }
        }
    }
    outChromaDist = bestChroma;
    return std::sqrt(bestSq);
}

// ============================================================================
// Step 3: Face, Hair & Torso Seed Detection + Body-Structure Prior
// ============================================================================

struct SubjectSeeds {
    bool hasSeeds = false;
    bool hasPortrait = false;
    float faceCx = 0.0f;
    float faceW = 0.0f;
    float faceH = 0.0f;
    std::vector<uint8_t> seedMask;     // 1 = Definite FG seed (face, hair, central torso)
    std::vector<float> bodyPriorMap;   // 0..1 anatomical body envelope
};

inline bool isSkinPixel(uint8_t r, uint8_t g, uint8_t b) {
    float rf = static_cast<float>(r), gf = static_cast<float>(g), bf = static_cast<float>(b);
    float cr = 0.500f * rf - 0.419f * gf - 0.081f * bf + 128.0f;
    float cb = -0.169f * rf - 0.331f * gf + 0.500f * bf + 128.0f;
    float y  = 0.299f * rf + 0.587f * gf + 0.114f * bf;
    bool rgbRule = (r > 60 && g > 35 && b > 20 && r > g && r > b &&
                    (static_cast<int>(r) - static_cast<int>(std::min(g, b))) > 15);
    bool yccRule = (y > 55.0f && cr >= 133.0f && cr <= 178.0f && cb >= 76.0f && cb <= 130.0f);
    return rgbRule && yccRule;
}

/**
 * Identifies Definite Foreground Seeds (face, hair, and central torso directly
 * below the face) and builds a body-structure envelope so connected clothing
 * matching the background color (e.g., light gray shirt on light gray wall) stays intact.
 */
SubjectSeeds buildSubjectSeeds(
    const Image& workImg,
    const std::vector<float>& mlProb,
    bool hasMlMask,
    const std::vector<float>& labDist,
    const std::vector<float>& edges,
    float bgLabThresh) {

    const int w = workImg.width;
    const int h = workImg.height;
    const int n = w * h;

    SubjectSeeds seeds;
    seeds.seedMask.assign(n, 0);
    seeds.bodyPriorMap.assign(n, 0.0f);

    // 1. Locate largest skin region (face) in upper 75% of the frame
    std::vector<uint8_t> skinMask(n, 0);
    const int marginX = std::max(2, w / 20);
    const int maxFaceY = (h * 75) / 100;

    for (int y = 2; y < maxFaceY; ++y) {
        for (int x = marginX; x < w - marginX; ++x) {
            int i = y * w + x;
            if (hasMlMask && mlProb[i] < 0.35f) continue;
            size_t idx = static_cast<size_t>(i) * 4;
            if (isSkinPixel(workImg.data[idx], workImg.data[idx + 1], workImg.data[idx + 2])) {
                skinMask[i] = 1;
            }
        }
    }

    std::vector<uint8_t> visited(n, 0);
    std::vector<int> bestFaceComp;
    std::queue<int> q;
    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};

    for (int i = 0; i < n; ++i) {
        if (visited[i] || !skinMask[i]) continue;
        std::vector<int> comp;
        visited[i] = 1;
        q.push(i);
        while (!q.empty()) {
            int u = q.front();
            q.pop();
            comp.push_back(u);
            int ux = u % w, uy = u / w;
            for (const auto& d : dirs) {
                int nx = ux + d[0], ny = uy + d[1];
                if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                int v = ny * w + nx;
                if (!visited[v] && skinMask[v]) {
                    visited[v] = 1;
                    q.push(v);
                }
            }
        }
        if (comp.size() > bestFaceComp.size()) {
            bestFaceComp = std::move(comp);
        }
    }

    const int minFaceArea = std::max(36, n / 220);
    if (static_cast<int>(bestFaceComp.size()) >= minFaceArea) {
        int x0 = w, y0 = h, x1 = 0, y1 = 0;
        double sumX = 0.0;
        for (int idx : bestFaceComp) {
            int px = idx % w, py = idx / w;
            x0 = std::min(x0, px);
            y0 = std::min(y0, py);
            x1 = std::max(x1, px);
            y1 = std::max(y1, py);
            sumX += px;
            seeds.seedMask[idx] = 1;
        }

        seeds.hasSeeds = true;
        seeds.hasPortrait = true;
        seeds.faceW = static_cast<float>(std::max(10, x1 - x0 + 1));
        seeds.faceH = static_cast<float>(std::max(10, y1 - y0 + 1));
        seeds.faceCx = static_cast<float>(sumX / bestFaceComp.size());

        // Hair seeds directly above/beside the face
        int hairTop = std::max(0, y0 - static_cast<int>(std::round(seeds.faceH * 0.55f)));
        int hairLeft = std::max(0, static_cast<int>(std::round(seeds.faceCx - seeds.faceW * 0.75f)));
        int hairRight = std::min(w - 1, static_cast<int>(std::round(seeds.faceCx + seeds.faceW * 0.75f)));
        for (int y = hairTop; y <= y1; ++y) {
            for (int x = hairLeft; x <= hairRight; ++x) {
                int i = y * w + x;
                bool hairByMl = hasMlMask && mlProb[i] >= 0.72f;
                bool hairByColor = labDist[i] > bgLabThresh * 1.15f;
                if (hairByMl || (!hasMlMask && hairByColor)) {
                    seeds.seedMask[i] = 1;
                }
            }
        }

        // Central neck & torso column seeds directly below the face
        const float neckTop = static_cast<float>(y1) - seeds.faceH * 0.05f;
        const float shoulderY = static_cast<float>(y1) + seeds.faceH * 0.25f;

        for (int y = static_cast<int>(std::max(0.0f, neckTop)); y < h; ++y) {
            float yf = static_cast<float>(y);
            float t = std::clamp((yf - neckTop) / std::max(12.0f, shoulderY - neckTop), 0.0f, 1.0f);
            float coreHalfW = seeds.faceW * (0.36f + 0.50f * t);
            float envHalfW = seeds.faceW * (0.65f + 1.15f * t);
            if (yf > shoulderY) {
                float below = std::min(1.0f, (yf - shoulderY) / std::max(20.0f, h - shoulderY));
                coreHalfW += seeds.faceW * 0.16f * below;
                envHalfW += seeds.faceW * 0.25f * below;
            }
            for (int x = 0; x < w; ++x) {
                float dx = std::abs(static_cast<float>(x) - seeds.faceCx);
                int i = y * w + x;
                // Mark neck & central torso as definite foreground seeds (unless ML strongly rejects exterior)
                if (dx <= coreHalfW && (!hasMlMask || mlProb[i] >= 0.18f)) {
                    seeds.seedMask[i] = 1;
                    seeds.bodyPriorMap[i] = 1.0f;
                } else if (dx <= envHalfW) {
                    float falloff = 1.0f - (dx - coreHalfW) / std::max(1.0f, envHalfW - coreHalfW);
                    seeds.bodyPriorMap[i] = std::max(seeds.bodyPriorMap[i], 0.30f + 0.55f * falloff);
                }
            }
        }

        // Edge-bounded outward torso region growing from central torso seeds
        std::vector<uint8_t> grown = seeds.seedMask;
        std::queue<int> gq;
        for (int i = 0; i < n; ++i) {
            if (seeds.seedMask[i] && (i / w) >= static_cast<int>(shoulderY)) gq.push(i);
        }
        while (!gq.empty()) {
            int u = gq.front();
            gq.pop();
            int ux = u % w, uy = u / w;
            size_t uIdx = static_cast<size_t>(u) * 4;
            if (std::abs(static_cast<float>(ux) - seeds.faceCx) > seeds.faceW * 2.0f) continue;

            for (const auto& d : dirs) {
                int nx = ux + d[0], ny = uy + d[1];
                if (nx < 3 || nx >= w - 3 || ny < static_cast<int>(shoulderY) || ny >= h) continue;
                int v = ny * w + nx;
                if (grown[v]) continue;
                size_t vIdx = static_cast<size_t>(v) * 4;
                float stepRgb = std::sqrt(distSqRgb(&workImg.data[uIdx], &workImg.data[vIdx]));
                if (edges[v] < 7.5f && stepRgb < 16.0f && seeds.bodyPriorMap[v] >= 0.25f) {
                    grown[v] = 1;
                    seeds.bodyPriorMap[v] = std::max(seeds.bodyPriorMap[v], 0.78f);
                    gq.push(v);
                }
            }
        }
    }

    // Also include high-confidence ML interior seeds if no face was detected
    if (!seeds.hasSeeds && hasMlMask) {
        for (int i = 0; i < n; ++i) {
            if (mlProb[i] >= 0.85f) {
                seeds.seedMask[i] = 1;
                seeds.hasSeeds = true;
            }
        }
    }

    return seeds;
}

/**
 * Computes edge-barrier geodesic distance from top and upper-side borders.
 */
std::vector<float> computeGeodesicBgBarrier(
    int w, int h,
    const std::vector<float>& labDist,
    const std::vector<float>& edges,
    float bgLabThresh) {

    const int n = w * h;
    std::vector<float> geo(n, std::numeric_limits<float>::max());
    struct Node {
        float dist;
        int idx;
        bool operator>(const Node& o) const { return dist > o.dist; }
    };
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> pq;

    const int upperLimit = (h * 68) / 100;
    for (int y = 0; y < upperLimit; ++y) {
        for (int x = 0; x < w; ++x) {
            if (x != 0 && x != w - 1 && y != 0) continue;
            int i = y * w + x;
            if (labDist[i] <= bgLabThresh * 1.3f) {
                geo[i] = labDist[i] * 0.15f;
                pq.push({geo[i], i});
            }
        }
    }

    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    while (!pq.empty()) {
        Node cur = pq.top();
        pq.pop();
        if (cur.dist > geo[cur.idx]) continue;

        int ux = cur.idx % w, uy = cur.idx / w;
        for (const auto& d : dirs) {
            int nx = ux + d[0], ny = uy + d[1];
            if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
            int ni = ny * w + nx;
            float edgePenalty = std::max(0.0f, edges[ni] - 3.0f) * 2.2f;
            float colorPenalty = std::max(0.0f, labDist[ni] - bgLabThresh * 0.6f) * 0.7f;
            float nd = cur.dist + 0.25f + edgePenalty + colorPenalty;
            if (nd < geo[ni]) {
                geo[ni] = nd;
                pq.push({nd, ni});
            }
        }
    }
    return geo;
}

// ============================================================================
// Step 4: Flat-Array Dinic's Max-Flow & ML-Primary GrabCut Refinement
// ============================================================================

class DinicGraph {
public:
    struct Edge {
        int to;
        int next;
        float cap;
    };

    explicit DinicGraph(int n, size_t expectedEdges)
        : head_(n, -1), level_(n), ptr_(n), bfsQueue_(n) {
        edges_.reserve(expectedEdges);
    }

    void addDirectedEdge(int u, int v, float cap) {
        edges_.push_back({v, head_[u], cap});
        head_[u] = static_cast<int>(edges_.size()) - 1;
        edges_.push_back({u, head_[v], 0.0f});
        head_[v] = static_cast<int>(edges_.size()) - 1;
    }

    void addUndirectedEdge(int u, int v, float cap) {
        edges_.push_back({v, head_[u], cap});
        head_[u] = static_cast<int>(edges_.size()) - 1;
        edges_.push_back({u, head_[v], cap});
        head_[v] = static_cast<int>(edges_.size()) - 1;
    }

    void solveMinCut(int s, int t) {
        const float kEps = 0.05f;
        while (bfs(s, t)) {
            ptr_ = head_;
            while (dfs(s, t, std::numeric_limits<float>::max()) > kEps) {
            }
        }
        bfs(s, t);
    }

    bool isSourceSide(int u) const {
        return level_[u] >= 0;
    }

private:
    std::vector<int> head_;
    std::vector<Edge> edges_;
    std::vector<int> level_;
    std::vector<int> ptr_;
    std::vector<int> bfsQueue_;

    bool bfs(int s, int t) {
        std::fill(level_.begin(), level_.end(), -1);
        level_[s] = 0;
        int qHead = 0, qTail = 0;
        bfsQueue_[qTail++] = s;
        while (qHead < qTail) {
            int u = bfsQueue_[qHead++];
            for (int eid = head_[u]; eid != -1; eid = edges_[eid].next) {
                const Edge& e = edges_[eid];
                if (e.cap > 0.02f && level_[e.to] < 0) {
                    level_[e.to] = level_[u] + 1;
                    bfsQueue_[qTail++] = e.to;
                }
            }
        }
        return level_[t] >= 0;
    }

    float dfs(int u, int t, float pushed) {
        if (pushed <= 0.02f || u == t) return pushed;
        for (int& eid = ptr_[u]; eid != -1; eid = edges_[eid].next) {
            Edge& e = edges_[eid];
            if (level_[e.to] != level_[u] + 1 || e.cap <= 0.02f) continue;
            float tr = dfs(e.to, t, std::min(pushed, e.cap));
            if (tr > 0.02f) {
                e.cap -= tr;
                edges_[eid ^ 1].cap += tr;
                return tr;
            }
        }
        return 0.0f;
    }
};

struct LabGmmModel {
    static constexpr int K = 4;
    std::array<LabColor, K> means;
    std::array<LabColor, K> vars;
    std::array<float, K> weights;

    void fit(const std::vector<LabColor>& pixels, const std::vector<uint8_t>& mask, uint8_t targetLabel) {
        std::vector<LabColor> subset;
        subset.reserve(pixels.size() / 2);
        for (size_t i = 0; i < pixels.size(); ++i) {
            if (mask[i] == targetLabel) subset.push_back(pixels[i]);
        }
        if (subset.empty()) {
            for (int k = 0; k < K; ++k) {
                means[k] = (targetLabel == 1) ? LabColor{50.0f, 0.0f, 0.0f} : LabColor{85.0f, 0.0f, 0.0f};
                vars[k] = LabColor{225.0f, 225.0f, 225.0f};
                weights[k] = 1.0f / K;
            }
            return;
        }

        for (int k = 0; k < K; ++k) {
            means[k] = subset[(subset.size() * static_cast<size_t>(k)) / K];
        }
        std::vector<int> assign(subset.size(), 0);
        for (int iter = 0; iter < 5; ++iter) {
            std::array<LabColor, K> sums{};
            std::array<int, K> cnt{};
            for (size_t i = 0; i < subset.size(); ++i) {
                int bestK = 0;
                float bestD = labShadowAwareDistSq(subset[i], means[0]);
                for (int k = 1; k < K; ++k) {
                    float d = labShadowAwareDistSq(subset[i], means[k]);
                    if (d < bestD) { bestD = d; bestK = k; }
                }
                assign[i] = bestK;
                sums[bestK].L += subset[i].L;
                sums[bestK].a += subset[i].a;
                sums[bestK].b += subset[i].b;
                cnt[bestK]++;
            }
            for (int k = 0; k < K; ++k) {
                if (cnt[k] > 0) {
                    float inv = 1.0f / cnt[k];
                    means[k].L = sums[k].L * inv;
                    means[k].a = sums[k].a * inv;
                    means[k].b = sums[k].b * inv;
                }
            }
        }
        std::array<LabColor, K> vSums{};
        std::array<int, K> cnt{};
        for (size_t i = 0; i < subset.size(); ++i) {
            int k = assign[i];
            cnt[k]++;
            float dL = subset[i].L - means[k].L;
            float da = subset[i].a - means[k].a;
            float db = subset[i].b - means[k].b;
            vSums[k].L += dL * dL;
            vSums[k].a += da * da;
            vSums[k].b += db * db;
        }
        for (int k = 0; k < K; ++k) {
            if (cnt[k] > 0) {
                float inv = 1.0f / cnt[k];
                vars[k].L = std::max(25.0f, vSums[k].L * inv);
                vars[k].a = std::max(16.0f, vSums[k].a * inv);
                vars[k].b = std::max(16.0f, vSums[k].b * inv);
                weights[k] = static_cast<float>(cnt[k]) / static_cast<float>(subset.size());
            } else {
                vars[k] = LabColor{225.0f, 225.0f, 225.0f};
                weights[k] = 0.0f;
            }
        }
    }

    float nll(const LabColor& c) const {
        float best = 1e6f;
        for (int k = 0; k < K; ++k) {
            if (weights[k] <= 1e-5f) continue;
            float dL = c.L - means[k].L;
            float da = c.a - means[k].a;
            float db = c.b - means[k].b;
            float mah = 0.5f * (dL * dL / vars[k].L + da * da / vars[k].a + db * db / vars[k].b);
            float logDet = 0.5f * std::log(vars[k].L * vars[k].a * vars[k].b);
            float score = mah + logDet - std::log(weights[k]);
            if (score < best) best = score;
        }
        return std::max(0.0f, best);
    }
};

/**
 * Resizes the browser ML confidence mask (0..255) onto the working grid [0.0..1.0].
 */
std::vector<float> resizeMlMaskToWork(
    const uint8_t* mlMaskBytes, size_t mlMaskLen, int mlW, int mlH,
    int workW, int workH, bool& outHasMl) {

    std::vector<float> prob(static_cast<size_t>(workW) * workH, 0.5f);
    outHasMl = (mlMaskBytes != nullptr && mlW > 0 && mlH > 0 &&
                mlMaskLen >= static_cast<size_t>(mlW) * static_cast<size_t>(mlH));
    if (!outHasMl) return prob;

    for (int y = 0; y < workH; ++y) {
        float sy = ((y + 0.5f) * mlH / static_cast<float>(workH)) - 0.5f;
        int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, mlH - 1);
        int y1 = std::min(y0 + 1, mlH - 1);
        float fy = std::clamp(sy - y0, 0.0f, 1.0f);

        for (int x = 0; x < workW; ++x) {
            float sx = ((x + 0.5f) * mlW / static_cast<float>(workW)) - 0.5f;
            int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, mlW - 1);
            int x1 = std::min(x0 + 1, mlW - 1);
            float fx = std::clamp(sx - x0, 0.0f, 1.0f);

            float p00 = mlMaskBytes[y0 * mlW + x0] / 255.0f;
            float p10 = mlMaskBytes[y0 * mlW + x1] / 255.0f;
            float p01 = mlMaskBytes[y1 * mlW + x0] / 255.0f;
            float p11 = mlMaskBytes[y1 * mlW + x1] / 255.0f;
            float top = p00 * (1.0f - fx) + p10 * fx;
            float bot = p01 * (1.0f - fx) + p11 * fx;
            prob[y * workW + x] = std::clamp(top * (1.0f - fy) + bot * fy, 0.0f, 1.0f);
        }
    }
    return prob;
}

/**
 * Refines the primary ML person mask using shadow-aware CIE Lab border clusters,
 * edge/texture density checks, foreground seeds (face/hair/torso), and 8-connected GrabCut.
 */
std::vector<uint8_t> runMlRefinedSegmentation(
    const Image& workImg,
    const std::vector<float>& mlProb,
    bool hasMlMask,
    int sensitivity,
    int refineTolerance,
    BackgroundModel& outBgModel,
    SubjectSeeds& outSeeds,
    std::vector<float>& outLabDist,
    std::vector<float>& outTexture) {

    const int w = workImg.width;
    const int h = workImg.height;
    const int n = w * h;

    std::vector<LabColor> labPixels(n);
    for (int i = 0; i < n; ++i) {
        labPixels[i] = rgbToLab(workImg.data[i * 4], workImg.data[i * 4 + 1], workImg.data[i * 4 + 2]);
    }

    std::vector<float> edges;
    computeEdgeAndTextureMaps(workImg, edges, outTexture);

    outBgModel = estimateBorderBackgroundModel(workImg, labPixels, mlProb, hasMlMask);

    outLabDist.resize(n);
    std::vector<float> chromaDist(n);
    for (int i = 0; i < n; ++i) {
        outLabDist[i] = pixelLabBgDistance(outBgModel, labPixels[i], chromaDist[i]);
    }

    const float sens = static_cast<float>(std::clamp(sensitivity, 0, 100)) / 100.0f;
    const float ref = static_cast<float>(std::clamp(refineTolerance, 0, 100)) / 100.0f;

    // Shadow-aware Lab tolerance tuned by the Refine slider
    const float bgLabThresh = 5.5f + 16.0f * ref + outBgModel.baseSpread * 0.70f;
    const float fgLabThresh = bgLabThresh * 1.9f + 6.0f;
    const float mlCutoff = 0.30f + 0.38f * sens; // Sensitivity shifts ML threshold around 0.30..0.68

    outSeeds = buildSubjectSeeds(workImg, mlProb, hasMlMask, outLabDist, edges, bgLabThresh);
    std::vector<float> geoDist = computeGeodesicBgBarrier(w, h, outLabDist, edges, bgLabThresh);
    const float geoBgLimit = 8.0f + 10.0f * ref;

    // 3-zone Trimap: 0 = Sure BG, 1 = Uncertain BG, 2 = Uncertain FG, 3 = Sure FG
    std::vector<uint8_t> trimap(n, 2);
    std::vector<uint8_t> mask(n, 1);

    // Flood from confident ML background (p < 0.25) through smooth Lab-shadow pixels
    // to catch soft wall shadows touching the background (even if ML bled p ~ 0.65)
    std::vector<uint8_t> shadowFlood(n, 0);
    if (hasMlMask) {
        std::queue<int> sq;
        const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (int i = 0; i < n; ++i) {
            if (mlProb[i] < 0.25f && outSeeds.seedMask[i] == 0) {
                shadowFlood[i] = 1;
                sq.push(i);
            }
        }
        while (!sq.empty()) {
            int u = sq.front();
            sq.pop();
            int ux = u % w, uy = u / w;
            for (const auto& d : dirs) {
                int nx = ux + d[0], ny = uy + d[1];
                if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                int v = ny * w + nx;
                if (shadowFlood[v] || outSeeds.seedMask[v] == 1) continue;
                bool smooth = (outTexture[v] < 5.0f && edges[v] < 6.5f);
                bool shadowLab = (outLabDist[v] <= bgLabThresh && chromaDist[v] <= (5.0f + 8.0f * ref));
                if (smooth && shadowLab && mlProb[v] < 0.80f) {
                    shadowFlood[v] = 1;
                    sq.push(v);
                }
            }
        }
    }

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int i = y * w + x;
            bool onOuterEdge = (x < 2 || x >= w - 2 || y < 2);
            bool smoothTexture = (outTexture[i] < 5.0f && edges[i] < 7.0f);
            bool matchesShadowWall = (outLabDist[i] <= bgLabThresh && chromaDist[i] <= (5.0f + 8.0f * ref));

            if (outSeeds.seedMask[i] == 1) {
                trimap[i] = 3; // Definite FG seeds (face, hair, central torso)
                mask[i] = 1;
            } else if (hasMlMask) {
                float p = mlProb[i];
                if (p <= 0.12f || (onOuterEdge && p < 0.60f && matchesShadowWall)) {
                    trimap[i] = 0; // Sure BG
                    mask[i] = 0;
                } else if (p >= 0.86f) {
                    // High-confidence ML person region (protects light-gray shirts from color erasure)
                    trimap[i] = 3;
                    mask[i] = 1;
                } else if (shadowFlood[i] == 1 || p < mlCutoff) {
                    trimap[i] = 1;
                    mask[i] = 0;
                } else {
                    trimap[i] = 2; // Uncertain FG-leaning (hair strands, garment edges)
                    mask[i] = 1;
                }
            } else {
                // Fallback when invoked without an ML mask
                float d = outLabDist[i];
                float g = geoDist[i];
                float bp = outSeeds.bodyPriorMap[i];
                if (onOuterEdge && d < fgLabThresh) {
                    trimap[i] = 0; mask[i] = 0;
                } else if (d <= bgLabThresh * 0.75f && g <= geoBgLimit && smoothTexture) {
                    trimap[i] = 0; mask[i] = 0;
                } else if (bp >= 0.45f && g > geoBgLimit) {
                    trimap[i] = 2; mask[i] = 1;
                } else if (d <= bgLabThresh && g <= geoBgLimit * 1.5f) {
                    trimap[i] = 1; mask[i] = 0;
                } else if (d >= fgLabThresh) {
                    trimap[i] = 3; mask[i] = 1;
                } else {
                    trimap[i] = 2; mask[i] = 1;
                }
            }
        }
    }

    // Compute 8-connected contrast parameter beta
    double diffSum = 0.0;
    int diffCount = 0;
    const int nOffsets[4][2] = {{1, 0}, {0, 1}, {1, 1}, {-1, 1}};
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t pIdx = static_cast<size_t>(y * w + x) * 4;
            for (const auto& off : nOffsets) {
                int nx = x + off[0], ny = y + off[1];
                if (nx < 0 || nx >= w || ny >= h) continue;
                size_t qIdx = static_cast<size_t>(ny * w + nx) * 4;
                diffSum += distSqRgb(&workImg.data[pIdx], &workImg.data[qIdx]);
                diffCount++;
            }
        }
    }
    float avgDiffSq = (diffCount > 0) ? static_cast<float>(diffSum / diffCount) : 500.0f;
    float beta = 1.0f / (2.0f * std::max(16.0f, avgDiffSq));
    constexpr float kGamma = 34.0f;
    constexpr float kDiagInv = 0.70710678f;
    constexpr float kInf = 1000.0f;

    std::vector<float> capR(n, 0.0f), capD(n, 0.0f), capDR(n, 0.0f), capDL(n, 0.0f);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int i = y * w + x;
            size_t pIdx = static_cast<size_t>(i) * 4;
            if (x + 1 < w) {
                capR[i] = kGamma * std::exp(-beta * distSqRgb(&workImg.data[pIdx], &workImg.data[pIdx + 4]));
            }
            if (y + 1 < h) {
                size_t dIdx = static_cast<size_t>((y + 1) * w + x) * 4;
                capD[i] = kGamma * std::exp(-beta * distSqRgb(&workImg.data[pIdx], &workImg.data[dIdx]));
                if (x + 1 < w) {
                    capDR[i] = kGamma * kDiagInv * std::exp(-beta * distSqRgb(&workImg.data[pIdx], &workImg.data[dIdx + 4]));
                }
                if (x - 1 >= 0) {
                    capDL[i] = kGamma * kDiagInv * std::exp(-beta * distSqRgb(&workImg.data[pIdx], &workImg.data[dIdx - 4]));
                }
            }
        }
    }

    LabGmmModel fgGmm, bgGmm;
    const int srcNode = n;
    const int dstNode = n + 1;

    for (int iter = 0; iter < 3; ++iter) {
        fgGmm.fit(labPixels, mask, 1);
        bgGmm.fit(labPixels, mask, 0);

        DinicGraph graph(n + 2, static_cast<size_t>(n) * 12);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                int i = y * w + x;
                float capS = 0.0f;
                float capT = 0.0f;

                if (trimap[i] == 0) {
                    capS = 0.0f; capT = kInf;
                } else if (trimap[i] == 3) {
                    capS = kInf; capT = 0.0f;
                } else {
                    // 1. Primary ML Segmentation Likelihood
                    float mlFgCost = 0.0f, mlBgCost = 0.0f;
                    if (hasMlMask) {
                        float p = std::clamp(mlProb[i], 0.01f, 0.99f);
                        float pShift = std::clamp(p + (0.5f - mlCutoff) * 0.45f, 0.01f, 0.99f);
                        mlFgCost = -std::log(pShift) * 9.5f;
                        mlBgCost = -std::log(1.0f - pShift) * 9.5f;
                    }

                    // 2. Texture & Shadow-Aware Lab Refinement
                    bool smooth = (outTexture[i] < 5.0f && edges[i] < 7.0f);
                    bool shadowMatch = (outLabDist[i] <= bgLabThresh);
                    float behindEdge = (geoDist[i] > geoBgLimit) ? 1.0f : 0.0f;

                    // Downweight raw color GMM when ML is primary or inside textured clothing
                    float colorWeight = hasMlMask ? 0.20f : ((outSeeds.bodyPriorMap[i] > 0.1f || !smooth) ? 0.30f : 0.75f);
                    float fgColorCost = fgGmm.nll(labPixels[i]) * colorWeight;
                    float bgColorCost = bgGmm.nll(labPixels[i]) * colorWeight;

                    // Smooth wall/shadow regions reachable from ML background get pulled toward BG
                    float shadowRefineBg = (shadowFlood[i] == 1 || (smooth && shadowMatch && !hasMlMask && behindEdge < 0.5f))
                                           ? (6.0f + 12.0f * ref) : 0.0f;
                    // Textured clothing seams/folds & torso prior get protected as FG (never override shadowFlood)
                    float clothingProtect = (shadowFlood[i] == 0)
                                            ? ((outSeeds.bodyPriorMap[i] * 7.5f * behindEdge) +
                                               ((!smooth && behindEdge > 0.5f) ? 4.0f : 0.0f))
                                            : 0.0f;

                    float fgCost = mlFgCost + fgColorCost + shadowRefineBg - clothingProtect;
                    float bgCost = mlBgCost + bgColorCost;

                    capS = std::max(0.01f, bgCost);
                    capT = std::max(0.01f, fgCost);
                    float common = std::min(capS, capT);
                    capS -= common;
                    capT -= common;
                }

                if (capS > 0.02f) graph.addDirectedEdge(srcNode, i, capS);
                if (capT > 0.02f) graph.addDirectedEdge(i, dstNode, capT);

                auto addNeighbor = [&](int j, float cap) {
                    if ((trimap[i] == 0 && trimap[j] == 0) || (trimap[i] == 3 && trimap[j] == 3)) return;
                    if (cap > 0.02f) graph.addUndirectedEdge(i, j, cap);
                };
                if (x + 1 < w) addNeighbor(i + 1, capR[i]);
                if (y + 1 < h) {
                    addNeighbor(i + w, capD[i]);
                    if (x + 1 < w) addNeighbor(i + w + 1, capDR[i]);
                    if (x - 1 >= 0) addNeighbor(i + w - 1, capDL[i]);
                }
            }
        }

        graph.solveMinCut(srcNode, dstNode);
        for (int i = 0; i < n; ++i) {
            if (trimap[i] == 0) mask[i] = 0;
            else if (trimap[i] == 3) mask[i] = 1;
            else mask[i] = graph.isSourceSide(i) ? 1 : 0;
        }
    }

    return mask;
}

// ============================================================================
// Step 5: Seed-Based Connected Component, Border Cleanup & Hole Filling
// ============================================================================

std::vector<uint8_t> morphDilate(const std::vector<uint8_t>& mask, int w, int h, int radius) {
    std::vector<uint8_t> out(mask.size(), 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t hit = 0;
            for (int dy = -radius; dy <= radius && !hit; ++dy) {
                int ny = std::clamp(y + dy, 0, h - 1);
                for (int dx = -radius; dx <= radius; ++dx) {
                    int nx = std::clamp(x + dx, 0, w - 1);
                    if (mask[ny * w + nx] != 0) {
                        hit = 1;
                        break;
                    }
                }
            }
            out[y * w + x] = hit;
        }
    }
    return out;
}

/**
 * Keeps ONLY the foreground connected component containing the Definite Foreground
 * seeds (face, hair, central torso), removes any smooth border-touching background
 * bleeds matching the Lab background model, closes small edge notches, and fills
 * all interior holes inside the subject.
 */
void cleanupSeedConnectedAndFillHoles(
    std::vector<uint8_t>& mask,
    const SubjectSeeds& seeds,
    const std::vector<float>& mlProb,
    bool hasMlMask,
    const std::vector<float>& labDist,
    const std::vector<float>& texture,
    int refineTolerance,
    int w,
    int h) {

    const int n = w * h;
    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    const float ref = static_cast<float>(std::clamp(refineTolerance, 0, 100)) / 100.0f;
    const float borderBgThresh = 7.0f + 14.0f * ref;

    // 1. Force definite subject seeds (face, hair, central torso) to foreground
    for (int i = 0; i < n; ++i) {
        if (seeds.seedMask[i] == 1) mask[i] = 1;
    }

    // 2. Remove smooth border-touching foreground bleeds that match the background Lab model
    //    (Never erase high-confidence ML pixels or lower-side portrait shirt sleeves)
    std::queue<int> bq;
    std::vector<uint8_t> borderCleared(n, 0);
    const int maxBorderY = seeds.hasPortrait ? (h * 65) / 100 : h;
    for (int y = 0; y < maxBorderY; ++y) {
        for (int x = 0; x < w; ++x) {
            bool onUpperOrSide = (x == 0 || x == w - 1 || y == 0);
            if (!onUpperOrSide) continue;
            int i = y * w + x;
            bool lowMlOrNoMl = (!hasMlMask || mlProb[i] < 0.78f);
            if (mask[i] == 1 && seeds.seedMask[i] == 0 && lowMlOrNoMl &&
                texture[i] < 4.5f && labDist[i] <= borderBgThresh) {
                borderCleared[i] = 1;
                mask[i] = 0;
                bq.push(i);
            }
        }
    }
    while (!bq.empty()) {
        int u = bq.front();
        bq.pop();
        int ux = u % w, uy = u / w;
        for (const auto& d : dirs) {
            int nx = ux + d[0], ny = uy + d[1];
            if (nx < 0 || nx >= w || ny < 0 || ny >= maxBorderY) continue;
            int v = ny * w + nx;
            if (borderCleared[v] || mask[v] == 0 || seeds.seedMask[v] == 1) continue;
            if (hasMlMask && mlProb[v] >= 0.78f) continue;
            if (texture[v] < 4.5f && labDist[v] <= borderBgThresh) {
                borderCleared[v] = 1;
                mask[v] = 0;
                bq.push(v);
            }
        }
    }

    // 3. Seed-based connected component: keep ONLY components containing foreground seeds
    std::vector<uint8_t> visited(n, 0);
    std::vector<int> keepPixels;
    std::vector<int> largestFallback;
    std::queue<int> q;

    for (int i = 0; i < n; ++i) {
        if (visited[i] || mask[i] != 1) continue;
        std::vector<int> comp;
        bool containsSeed = false;
        visited[i] = 1;
        q.push(i);
        while (!q.empty()) {
            int u = q.front();
            q.pop();
            comp.push_back(u);
            if (seeds.seedMask[u] == 1) containsSeed = true;
            int ux = u % w, uy = u / w;
            for (const auto& d : dirs) {
                int nx = ux + d[0], ny = uy + d[1];
                if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                int v = ny * w + nx;
                if (!visited[v] && mask[v] == 1) {
                    visited[v] = 1;
                    q.push(v);
                }
            }
        }
        if (containsSeed) {
            keepPixels.insert(keepPixels.end(), comp.begin(), comp.end());
        }
        if (comp.size() > largestFallback.size()) {
            largestFallback = std::move(comp);
        }
    }

    std::fill(mask.begin(), mask.end(), 0);
    const auto& chosen = keepPixels.empty() ? largestFallback : keepPixels;
    for (int idx : chosen) mask[idx] = 1;

    // 4. Morphological Closing (dilate -> border-clamped erode, radius 2) to seal gaps
    std::vector<uint8_t> dilated = morphDilate(mask, w, h, 2);
    std::vector<uint8_t> closed(n, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t keep = 1;
            for (int dy = -2; dy <= 2 && keep; ++dy) {
                int ny = std::clamp(y + dy, 0, h - 1);
                for (int dx = -2; dx <= 2; ++dx) {
                    int nx = std::clamp(x + dx, 0, w - 1);
                    if (dilated[ny * w + nx] == 0) { keep = 0; break; }
                }
            }
            closed[y * w + x] = keep;
        }
    }
    mask = std::move(closed);

    // 5. Topological Hole Filling: fill all interior pockets inside the subject
    std::vector<uint8_t> extBg(n, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (x != 0 && x != w - 1 && y != 0 && y != h - 1) continue;
            int i = y * w + x;
            if (mask[i] == 0 && !extBg[i]) {
                extBg[i] = 1;
                q.push(i);
            }
        }
    }
    while (!q.empty()) {
        int u = q.front();
        q.pop();
        int ux = u % w, uy = u / w;
        for (const auto& d : dirs) {
            int nx = ux + d[0], ny = uy + d[1];
            if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
            int v = ny * w + nx;
            if (mask[v] == 0 && !extBg[v]) {
                extBg[v] = 1;
                q.push(v);
            }
        }
    }
    for (int i = 0; i < n; ++i) {
        if (mask[i] == 0 && !extBg[i]) mask[i] = 1;
        if (seeds.seedMask[i] == 1) mask[i] = 1;
    }
}

// ============================================================================
// Step 6: Full-Res Edge Cleanup (Hole Fill, 1-2px Erosion, Feather, Decontaminate)
// ============================================================================

/**
 * Applies final full-resolution edge cleanup:
 *   1. Upsamples mask, keeps largest connected foreground region, and fills holes.
 *   2. Erodes the outer silhouette by 1-2 px (preserving bottom-edge clothing)
 *      and applies slight ~1.3 px edge feathering with a low-alpha threshold.
 *   3. Decontaminates ONLY semi-transparent boundary RGB pixels toward adjacent
 *      opaque foreground colors to remove any remaining wall/shadow edge halo.
 */
void applyEdgeCleanupAndDecontamination(
    Image& img,
    const std::vector<uint8_t>& workMask,
    int workW,
    int workH) {

    const int w = img.width;
    const int h = img.height;
    const int n = w * h;

    std::vector<float> baseAlpha(n, 0.0f);
    for (int y = 0; y < h; ++y) {
        float sy = ((y + 0.5f) * workH / static_cast<float>(h)) - 0.5f;
        int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, workH - 1);
        int y1 = std::min(y0 + 1, workH - 1);
        float fy = std::clamp(sy - y0, 0.0f, 1.0f);
        for (int x = 0; x < w; ++x) {
            float sx = ((x + 0.5f) * workW / static_cast<float>(w)) - 0.5f;
            int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, workW - 1);
            int x1 = std::min(x0 + 1, workW - 1);
            float fx = std::clamp(sx - x0, 0.0f, 1.0f);
            float top = workMask[y0 * workW + x0] * (1.0f - fx) + workMask[y0 * workW + x1] * fx;
            float bot = workMask[y1 * workW + x0] * (1.0f - fx) + workMask[y1 * workW + x1] * fx;
            baseAlpha[y * w + x] = top * (1.0f - fy) + bot * fy;
        }
    }

    // 1. 1-2 px edge erosion (border-clamped at bottom edge so clothing stays intact)
    std::vector<uint8_t> hardMask(n, 0);
    for (int i = 0; i < n; ++i) hardMask[i] = (baseAlpha[i] >= 0.52f) ? 1 : 0;

    const int erodePx = (std::max(w, h) >= 700) ? 2 : 1;
    std::vector<uint8_t> erodedEdge(n, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t keep = 1;
            for (int dy = -erodePx; dy <= erodePx && keep; ++dy) {
                int ny = (y + dy >= h) ? (h - 1) : (y + dy);
                if (ny < 0) { keep = 0; break; }
                for (int dx = -erodePx; dx <= erodePx; ++dx) {
                    int nx = x + dx;
                    if (nx < 0 || nx >= w || hardMask[ny * w + nx] == 0) { keep = 0; break; }
                }
            }
            erodedEdge[y * w + x] = keep;
        }
    }
    hardMask = std::move(erodedEdge);

    // 2. Keep largest connected foreground region & fill any full-res interior holes
    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    std::vector<uint8_t> visited(n, 0);
    std::vector<int> largestComp;
    std::queue<int> q;
    for (int i = 0; i < n; ++i) {
        if (visited[i] || hardMask[i] != 1) continue;
        std::vector<int> comp;
        visited[i] = 1;
        q.push(i);
        while (!q.empty()) {
            int u = q.front(); q.pop();
            comp.push_back(u);
            int ux = u % w, uy = u / w;
            for (const auto& d : dirs) {
                int nx = ux + d[0], ny = uy + d[1];
                if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                int v = ny * w + nx;
                if (!visited[v] && hardMask[v] == 1) { visited[v] = 1; q.push(v); }
            }
        }
        if (comp.size() > largestComp.size()) largestComp = std::move(comp);
    }
    std::fill(hardMask.begin(), hardMask.end(), 0);
    for (int idx : largestComp) hardMask[idx] = 1;

    std::vector<uint8_t> extBg(n, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (x != 0 && x != w - 1 && y != 0 && y != h - 1) continue;
            int i = y * w + x;
            if (hardMask[i] == 0 && !extBg[i]) { extBg[i] = 1; q.push(i); }
        }
    }
    while (!q.empty()) {
        int u = q.front(); q.pop();
        int ux = u % w, uy = u / w;
        for (const auto& d : dirs) {
            int nx = ux + d[0], ny = uy + d[1];
            if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
            int v = ny * w + nx;
            if (hardMask[v] == 0 && !extBg[v]) { extBg[v] = 1; q.push(v); }
        }
    }
    for (int i = 0; i < n; ++i) {
        if (hardMask[i] == 0 && !extBg[i]) hardMask[i] = 1;
    }

    // 3. Narrow 2px border band for Joint Bilateral edge smoothing & slight feathering
    constexpr int kBorderRadius = 2;
    std::vector<uint8_t> dilated = morphDilate(hardMask, w, h, kBorderRadius);
    std::vector<uint8_t> eroded(n, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t keep = 1;
            for (int dy = -kBorderRadius; dy <= kBorderRadius && keep; ++dy) {
                int ny = (y + dy >= h) ? (h - 1) : (y + dy);
                if (ny < 0) { keep = 0; break; }
                for (int dx = -kBorderRadius; dx <= kBorderRadius; ++dx) {
                    int nx = x + dx;
                    if (nx < 0 || nx >= w || hardMask[ny * w + nx] == 0) { keep = 0; break; }
                }
            }
            eroded[y * w + x] = keep;
        }
    }

    std::vector<float> maskAlpha(n, 0.0f);
    for (int i = 0; i < n; ++i) maskAlpha[i] = hardMask[i] ? 1.0f : 0.0f;

    std::vector<float> refinedAlpha = maskAlpha;
    constexpr int kJfRadius = 2;
    constexpr float kSigmaSpatialSq2 = 2.0f * 1.3f * 1.3f;
    constexpr float kSigmaColorSq2 = 2.0f * 22.0f * 22.0f;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int i = y * w + x;
            if (eroded[i] == 1) { refinedAlpha[i] = 1.0f; continue; }
            if (dilated[i] == 0) { refinedAlpha[i] = 0.0f; continue; }
            size_t cIdx = static_cast<size_t>(i) * 4;
            float aSum = 0.0f, wSum = 0.0f;
            for (int dy = -kJfRadius; dy <= kJfRadius; ++dy) {
                int ny = std::clamp(y + dy, 0, h - 1);
                for (int dx = -kJfRadius; dx <= kJfRadius; ++dx) {
                    int nx = std::clamp(x + dx, 0, w - 1);
                    int ni = ny * w + nx;
                    float sp = static_cast<float>(dx * dx + dy * dy);
                    float cd = distSqRgb(&img.data[cIdx], &img.data[static_cast<size_t>(ni) * 4]);
                    float wt = std::exp(-sp / kSigmaSpatialSq2 - cd / kSigmaColorSq2);
                    aSum += maskAlpha[ni] * wt;
                    wSum += wt;
                }
            }
            if (wSum > 1e-5f) refinedAlpha[i] = std::clamp(aSum / wSum, 0.0f, 1.0f);
        }
    }

    std::vector<float> tmpAlpha = refinedAlpha;
    const float kKernel[3] = {0.22f, 0.56f, 0.22f};
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int i = y * w + x;
            if (eroded[i] == 1 || dilated[i] == 0) continue;
            float acc = 0.0f;
            for (int k = -1; k <= 1; ++k) {
                acc += refinedAlpha[y * w + std::clamp(x + k, 0, w - 1)] * kKernel[k + 1];
            }
            tmpAlpha[i] = acc;
        }
    }

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int i = y * w + x;
            float finalA = tmpAlpha[i];
            if (eroded[i] == 1) finalA = 1.0f;
            else if (dilated[i] == 0) finalA = 0.0f;
            else {
                float acc = 0.0f;
                for (int k = -1; k <= 1; ++k) {
                    acc += tmpAlpha[std::clamp(y + k, 0, h - 1) * w + x] * kKernel[k + 1];
                }
                finalA = std::clamp(acc, 0.0f, 1.0f);
                if (finalA < 0.25f) finalA = 0.0f;
                else if (finalA > 0.94f) finalA = 1.0f;
            }
            img.data[static_cast<size_t>(i) * 4 + 3] =
                static_cast<uint8_t>(std::clamp(std::lround(finalA * 255.0f), 0L, 255L));
        }
    }

    // 4. Edge color decontamination strictly on semi-transparent boundary pixels (0 < alpha < 240)
    std::vector<uint8_t> finalAlphas(n);
    for (int i = 0; i < n; ++i) finalAlphas[i] = img.data[static_cast<size_t>(i) * 4 + 3];

    for (int y = 1; y < h - 1; ++y) {
        for (int x = 1; x < w - 1; ++x) {
            int i = y * w + x;
            uint8_t a = finalAlphas[i];
            if (a == 0 || a >= 240) continue;

            float fgR = 0.0f, fgG = 0.0f, fgB = 0.0f;
            int fgCnt = 0;
            for (int dy = -2; dy <= 2; ++dy) {
                int ny = std::clamp(y + dy, 0, h - 1);
                for (int dx = -2; dx <= 2; ++dx) {
                    int nx = std::clamp(x + dx, 0, w - 1);
                    int ni = ny * w + nx;
                    if (finalAlphas[ni] >= 240) {
                        size_t pIdx = static_cast<size_t>(ni) * 4;
                        fgR += img.data[pIdx + 0];
                        fgG += img.data[pIdx + 1];
                        fgB += img.data[pIdx + 2];
                        fgCnt++;
                    }
                }
            }
            if (fgCnt > 0) {
                fgR /= fgCnt; fgG /= fgCnt; fgB /= fgCnt;
                size_t curIdx = static_cast<size_t>(i) * 4;
                float mix = (1.0f - a / 255.0f) * 0.65f;
                img.data[curIdx + 0] = static_cast<uint8_t>(std::clamp(img.data[curIdx + 0] * (1.0f - mix) + fgR * mix, 0.0f, 255.0f));
                img.data[curIdx + 1] = static_cast<uint8_t>(std::clamp(img.data[curIdx + 1] * (1.0f - mix) + fgG * mix, 0.0f, 255.0f));
                img.data[curIdx + 2] = static_cast<uint8_t>(std::clamp(img.data[curIdx + 2] * (1.0f - mix) + fgB * mix, 0.0f, 255.0f));
            }
        }
    }
}

bool parseSolidBgColor(const std::string& bgColor, uint8_t& r, uint8_t& g, uint8_t& b) {
    if (bgColor.empty() || bgColor == "transparent") return false;
    if (bgColor == "white") { r = 255; g = 255; b = 255; return true; }
    if (bgColor == "blue") { r = 173; g = 216; b = 230; return true; }
    if (bgColor == "red") { r = 204; g = 34; b = 34; return true; }
    if (bgColor.size() == 7 && bgColor[0] == '#') {
        auto hexByte = [&](size_t idx, uint8_t& out) -> bool {
            auto hexVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return -1;
            };
            int hi = hexVal(bgColor[idx]), lo = hexVal(bgColor[idx + 1]);
            if (hi < 0 || lo < 0) return false;
            out = static_cast<uint8_t>((hi << 4) | lo);
            return true;
        };
        if (hexByte(1, r) && hexByte(3, g) && hexByte(5, b)) return true;
    }
    return false;
}

} // namespace

BgRemoveOutput removeImageBackgroundWithMask(
    const uint8_t* imageBytes,
    size_t imageLen,
    const uint8_t* mlMaskBytes,
    size_t mlMaskLen,
    int mlMaskW,
    int mlMaskH,
    int sensitivity,
    int refineTolerance,
    const std::string& bgColor) {

    BgRemoveOutput out;
    std::string err;

    Image src = decodeImage(imageBytes, imageLen, err);
    if (!err.empty() || !src.valid()) {
        out.error = err.empty() ? "Failed to decode input image." : err;
        return out;
    }

    constexpr int kMaxWorkDim = 256;
    int workW = src.width;
    int workH = src.height;
    if (workW > kMaxWorkDim || workH > kMaxWorkDim) {
        double scale = static_cast<double>(kMaxWorkDim) / std::max(workW, workH);
        workW = std::max(8, static_cast<int>(std::lround(src.width * scale)));
        workH = std::max(8, static_cast<int>(std::lround(src.height * scale)));
    }
    Image workImg = resizeImage(src, workW, workH, err);
    if (!err.empty() || !workImg.valid()) {
        out.error = err.empty() ? "Failed to prepare working image." : err;
        return out;
    }

    bool hasMlMask = false;
    std::vector<float> mlProb = resizeMlMaskToWork(
        mlMaskBytes, mlMaskLen, mlMaskW, mlMaskH, workW, workH, hasMlMask);

    BackgroundModel bgModel;
    SubjectSeeds seeds;
    std::vector<float> labDist;
    std::vector<float> texture;

    // 1. Primary ML mask + shadow-aware CIE Lab border model + texture + GrabCut refinement
    std::vector<uint8_t> workMask = runMlRefinedSegmentation(
        workImg, mlProb, hasMlMask, sensitivity, refineTolerance,
        bgModel, seeds, labDist, texture);

    // 2. Seed-based connected component, smooth border cleanup, closing & hole filling
    cleanupSeedConnectedAndFillHoles(
        workMask, seeds, mlProb, hasMlMask, labDist, texture, refineTolerance, workW, workH);

    // 3. Full-resolution 1-2 px edge erosion, hole fill, feathering & edge decontamination
    applyEdgeCleanupAndDecontamination(src, workMask, workW, workH);

    // 4. Optional solid background replacement
    uint8_t bgR = 255, bgG = 255, bgB = 255;
    if (parseSolidBgColor(bgColor, bgR, bgG, bgB)) {
        src = compositeOnBackground(src, bgR, bgG, bgB);
    }

    out.pngBytes = encodePng(src, err);
    if (!err.empty() || out.pngBytes.empty()) {
        out.error = err.empty() ? "PNG encoding failed." : err;
        out.pngBytes.clear();
        return out;
    }

    out.width = src.width;
    out.height = src.height;
    return out;
}

BgRemoveOutput removeImageBackground(
    const uint8_t* imageBytes,
    size_t imageLen,
    int sensitivity,
    const std::string& bgColor) {
    return removeImageBackgroundWithMask(
        imageBytes, imageLen, nullptr, 0, 0, 0, sensitivity, 50, bgColor);
}

} // namespace pictools
