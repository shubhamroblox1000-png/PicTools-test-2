# PicTools — Browser-Only C++17 & WebAssembly Image Studio

**PicTools** is a 100% client-side, static web application whose entire image-processing, compression, and PDF-generation core is written in **C++17** and compiled to **WebAssembly** (`pictools.js` + `pictools.wasm`) using **Emscripten**.

> **Privacy Guarantee:** Every operation runs locally inside the user's browser. No photo is ever uploaded to any server, and nothing is stored remotely.

---

## Features

1. **Passport Size Photo Maker (`cpp/passport.cpp`)**
   - Supports JPG and PNG uploads (with automatic EXIF orientation correction).
   - Presets: **India Passport (35 × 45 mm → 413 × 531 px @ 300 DPI)**, **US Passport (2 × 2 inch / 51 × 51 mm → 600 × 600 px @ 300 DPI)**, or **Custom (mm)**.
   - Interactive draggable/resizable crop box in the browser; coordinates are passed to C++ for exact cropping and Mitchell/Cubic resizing.
   - Background / border color options (**White**, **Blue**, **Red**).
   - Printable **4 × 6 inch** and **A4** sheet layouts with cut guides and spacing.

2. **Image Editor (`cpp/image_ops.cpp`)**
   - Hand-written C++17 RGBA pixel buffer operations (no OpenCV):
     - Rotate 90° left, 90° right, or custom angle (bilinear interpolation + expanded canvas).
     - Flip horizontal & vertical.
     - Interactive crop and resize (with aspect-ratio lock).
     - Brightness, contrast, and saturation sliders.
     - Grayscale (Rec.601 luminance), sepia, separable Gaussian blur, and 3×3 sharpening filter.
   - Live preview computed in WebAssembly and full-resolution export (JPEG or PNG).

3. **Image Size Reducer (`cpp/compressor.cpp`)**
   - Compresses an image to at or just under a target size in KB (e.g., 50 KB, 100 KB, 200 KB).
   - Uses **binary search on JPEG quality** (1–100, prioritizing sensible quality first), and progressively steps down dimensions if the target KB cannot be reached at full resolution.
   - Displays original size, compressed size, percentage saved, and final JPEG quality used.

4. **Image to PDF (`cpp/pdf_writer.cpp`)**
   - Custom zero-dependency **PDF 1.4 writer** written from scratch in C++.
   - Embeds baseline JPEG streams using `/Filter /DCTDecode`, emits Page/Content/XObject objects, and builds a valid 20-byte-entry `xref` table and `trailer`.
   - Supports single or multi-image merging, page reordering, page sizes (**A4**, **Letter**, **Fit to Image**), portrait/landscape orientation, and configurable margins in mm.

5. **Background Remover (`cpp/bg_remover.cpp`)**
   - Estimates background colors by sampling corners and outer border edges.
   - Separates foreground from background via perceptual color distance + iterative **GrabCut-style segmentation** (GMM appearance models + Dinic's s-t min-cut).
   - Cleans noisy specks and pinholes with morphological opening/closing and connected-component filtering.
   - Applies color-projection alpha matting and edge feathering, outputting a transparent PNG or solid-color PNG (White, Blue, Red, or Custom).

---

## Project Structure

```text
pictools/
├── cpp/
│   ├── CMakeLists.txt
│   ├── build.sh
│   ├── build.bat
│   ├── main.cpp            # Embind exports (makePassport, editImage, compressToKb, imagesToPdf, removeBackground)
│   ├── image_ops.h/.cpp    # EXIF parser, RGBA pixel ops, JSON operation pipeline
│   ├── passport.h/.cpp     # 300 DPI passport maker & 4x6 / A4 sheet generator
│   ├── compressor.h/.cpp   # Binary-search target-KB JPEG compressor
│   ├── pdf_writer.h/.cpp   # Custom PDF 1.4 writer with DCTDecode + xref table
│   ├── bg_remover.h/.cpp   # Corner/edge sampling, GrabCut min-cut, morphology & alpha matting
│   └── third_party/
│       ├── stb_image.h
│       ├── stb_image_write.h
│       └── stb_image_resize2.h
├── public/
│   ├── index.html
│   ├── style.css
│   ├── app.js
│   └── wasm/
│       ├── pictools.js     # Prebuilt Emscripten ES6 glue module
│       └── pictools.wasm   # Prebuilt WebAssembly binary
├── vercel.json             # Static site output dir + application/wasm header
├── .gitignore              # Keeps public/wasm/ tracked
└── README.md
```

---

## Building C++ to WebAssembly (Emscripten)

Install and activate [Emscripten (emsdk)](https://emscripten.org/docs/getting_started/downloads.html), then run one of the following from the project root:

### Option A: Direct `emcc` command (Linux / macOS / Git Bash)
```bash
./cpp/build.sh
```
Or manually:
```bash
emcc -std=c++17 -O3 -Icpp \
  cpp/main.cpp cpp/image_ops.cpp cpp/passport.cpp cpp/compressor.cpp cpp/pdf_writer.cpp cpp/bg_remover.cpp \
  -o public/wasm/pictools.js \
  --bind \
  -s MODULARIZE=1 \
  -s EXPORT_ES6=1 \
  -s ALLOW_MEMORY_GROWTH=1 \
  -s DEFAULT_TO_CXX=1 \
  -s EXPORTED_RUNTIME_METHODS='["HEAPU8"]'
```

### Option B: Windows (`build.bat`)
```bat
cpp\build.bat
```

### Option C: CMake with Emscripten toolchain
```bash
emcmake cmake -S cpp -B cpp/build
cmake --build cpp/build
```

---

## Testing Locally

WebAssembly files (`.wasm`) must be served over HTTP (opening `index.html` via `file://` will be blocked by browser CORS/MIME rules). Start a local static server from `public/`:

```bash
python -m http.server 8080 --directory public
```
Then open `http://localhost:8080` in your browser.

---

## Push to GitHub

Because `public/wasm/pictools.js` and `public/wasm/pictools.wasm` are already built and NOT ignored by `.gitignore`, Vercel does not need Emscripten during deployment.

```bash
git init
git add .
git commit -m "Initial commit: PicTools C++17 WebAssembly static site"
git branch -M main
git remote add origin https://github.com/<your-username>/pictools.git
git push -u origin main
```

---

## Deploy on Vercel

1. Sign in to [Vercel](https://vercel.com) and click **Add New → Project**.
2. Import your `pictools` GitHub repository.
3. Configure Project Settings:
   - **Framework Preset:** `Other`
   - **Build Command:** *(leave empty / override off — prebuilt WASM is committed)*
   - **Output Directory:** `public`
4. Click **Deploy**. `vercel.json` automatically configures `Content-Type: application/wasm` for `.wasm` files.
