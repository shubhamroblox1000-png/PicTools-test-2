import createPicToolsModule from './wasm/pictools.js';

const MAX_FILE_BYTES = 20 * 1024 * 1024; // 20 MB

let wasm = null;

// ============================================================================
// UI Helpers, Error Handling, Formatting & WASM Memory Safety
// ============================================================================

const wasmStatusEl = document.getElementById('wasmStatus');
const errorBannerEl = document.getElementById('errorBanner');
const errorTextEl = document.getElementById('errorText');
const errorCloseEl = document.getElementById('errorClose');
const loadingOverlayEl = document.getElementById('loadingOverlay');
const loadingTextEl = document.getElementById('loadingText');

function showError(msg) {
  errorTextEl.textContent = msg;
  errorBannerEl.classList.remove('hidden');
}

function clearError() {
  errorBannerEl.classList.add('hidden');
  errorTextEl.textContent = '';
}

errorCloseEl.addEventListener('click', clearError);

function setLoading(active, text = 'Processing in C++ WebAssembly...') {
  loadingTextEl.textContent = text;
  loadingOverlayEl.classList.toggle('hidden', !active);
}

function formatBytes(bytes) {
  if (!Number.isFinite(bytes) || bytes < 0) return '0 B';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(2)} MB`;
}

function validateImageFile(file) {
  if (!file) return 'No file selected.';
  const name = (file.name || '').toLowerCase();
  const validExt = name.endsWith('.jpg') || name.endsWith('.jpeg') || name.endsWith('.png');
  const validMime = file.type === 'image/jpeg' || file.type === 'image/png';
  if (!validExt && !validMime) {
    return `"${file.name}" is not supported. Please choose a JPG or PNG image.`;
  }
  if (file.size <= 0) {
    return `"${file.name}" is empty.`;
  }
  if (file.size > MAX_FILE_BYTES) {
    return `"${file.name}" exceeds the 20 MB browser limit (${formatBytes(file.size)}).`;
  }
  return null;
}

async function readFileBytes(file) {
  const buf = await file.arrayBuffer();
  return new Uint8Array(buf);
}

function withWasmInput(bytes, callback) {
  if (!wasm) throw new Error('WebAssembly engine is still loading.');
  const ptr = wasm.allocBuffer(bytes.length);
  if (!ptr) throw new Error('Failed to allocate WASM memory for input image.');
  try {
    wasm.HEAPU8.set(bytes, ptr);
    return callback(ptr, bytes.length);
  } finally {
    wasm.freeBuffer(ptr);
  }
}

function consumeWasmResult(res, mimeType) {
  try {
    if (res.error && res.error.length > 0) {
      throw new Error(res.error);
    }
    let blob = null;
    if (res.ptr && res.length > 0) {
      const view = wasm.HEAPU8.subarray(res.ptr, res.ptr + res.length);
      const copy = new Uint8Array(view);
      blob = new Blob([copy], { type: mimeType });
    }
    return {
      blob,
      width: res.width,
      height: res.height,
      originalSize: res.originalSize,
      newSize: res.newSize,
      quality: res.quality,
      extra: res.extra
    };
  } finally {
    if (res && res.ptr) {
      wasm.freeBuffer(res.ptr);
    }
  }
}

function bindDropzone(dropzoneEl, inputEl, onFiles) {
  dropzoneEl.addEventListener('click', () => inputEl.click());
  dropzoneEl.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' || e.key === ' ') {
      e.preventDefault();
      inputEl.click();
    }
  });
  dropzoneEl.addEventListener('dragover', (e) => {
    e.preventDefault();
    dropzoneEl.classList.add('dragover');
  });
  dropzoneEl.addEventListener('dragleave', () => {
    dropzoneEl.classList.remove('dragover');
  });
  dropzoneEl.addEventListener('drop', (e) => {
    e.preventDefault();
    dropzoneEl.classList.remove('dragover');
    if (e.dataTransfer?.files?.length) {
      onFiles(e.dataTransfer.files);
    }
  });
  inputEl.addEventListener('change', () => {
    if (inputEl.files?.length) {
      onFiles(inputEl.files);
      inputEl.value = '';
    }
  });
}

// ============================================================================
// Top Navigation Tabs
// ============================================================================

document.querySelectorAll('.tab-btn').forEach((btn) => {
  btn.addEventListener('click', () => {
    clearError();
    const target = btn.dataset.tab;
    document.querySelectorAll('.tab-btn').forEach((b) => {
      const active = b === btn;
      b.classList.toggle('active', active);
      b.setAttribute('aria-selected', String(active));
    });
    document.querySelectorAll('.tab-panel').forEach((panel) => {
      panel.classList.toggle('active', panel.id === `tab-${target}`);
    });
  });
});

// ============================================================================
// TAB 1: PASSPORT PHOTO MAKER
// ============================================================================

const pp = {
  bytes: null,
  fileName: '',
  origW: 0,
  origH: 0,
  bitmap: null,
  crop: { x: 0, y: 0, w: 0, h: 0 }, // In original image pixels
  dragMode: null, // 'move' | 'se'
  dragStart: { mx: 0, my: 0, x: 0, y: 0, w: 0, h: 0 },
  resultUrl: null
};

const ppDropzone = document.getElementById('ppDropzone');
const ppFileInput = document.getElementById('ppFileInput');
const ppMeta = document.getElementById('ppMeta');
const ppPreset = document.getElementById('ppPreset');
const ppCustomDims = document.getElementById('ppCustomDims');
const ppCustomW = document.getElementById('ppCustomW');
const ppCustomH = document.getElementById('ppCustomH');
const ppSheetMode = document.getElementById('ppSheetMode');
const ppResetCropBtn = document.getElementById('ppResetCropBtn');
const ppGenerateBtn = document.getElementById('ppGenerateBtn');
const ppCropCanvas = document.getElementById('ppCropCanvas');
const ppPlaceholder = document.getElementById('ppPlaceholder');
const ppCropInfo = document.getElementById('ppCropInfo');
const ppResultImg = document.getElementById('ppResultImg');
const ppResultPlaceholder = document.getElementById('ppResultPlaceholder');
const ppResultStats = document.getElementById('ppResultStats');
const ppDownloadBar = document.getElementById('ppDownloadBar');
const ppDownloadMeta = document.getElementById('ppDownloadMeta');
const ppDownloadLink = document.getElementById('ppDownloadLink');

function getPassportTargetAspect() {
  const id = Number(ppPreset.value);
  if (id === 0) return 35.0 / 45.0;
  if (id === 1) return 1.0;
  const w = Math.max(10, Math.min(300, Number(ppCustomW.value) || 35));
  const h = Math.max(10, Math.min(300, Number(ppCustomH.value) || 45));
  return w / h;
}

function resetPassportCropBox() {
  if (!pp.origW || !pp.origH) return;
  const aspect = getPassportTargetAspect();
  let cw = pp.origW * 0.78;
  let ch = cw / aspect;
  if (ch > pp.origH * 0.85) {
    ch = pp.origH * 0.85;
    cw = ch * aspect;
  }
  if (cw > pp.origW) {
    cw = pp.origW;
    ch = cw / aspect;
  }
  pp.crop = {
    x: Math.round((pp.origW - cw) / 2),
    y: Math.round((pp.origH - ch) / 2),
    w: Math.max(20, Math.round(cw)),
    h: Math.max(20, Math.round(ch))
  };
  drawPassportCropCanvas();
}

function drawPassportCropCanvas() {
  if (!pp.bitmap || !pp.origW) return;
  const maxDisplay = 520;
  const scale = Math.min(1, maxDisplay / Math.max(pp.origW, pp.origH));
  const cw = Math.max(1, Math.round(pp.origW * scale));
  const ch = Math.max(1, Math.round(pp.origH * scale));
  ppCropCanvas.width = cw;
  ppCropCanvas.height = ch;

  const ctx = ppCropCanvas.getContext('2d');
  ctx.clearRect(0, 0, cw, ch);
  ctx.drawImage(pp.bitmap, 0, 0, cw, ch);

  const rx = pp.crop.x * scale;
  const ry = pp.crop.y * scale;
  const rw = pp.crop.w * scale;
  const rh = pp.crop.h * scale;

  // Dim outside crop area
  ctx.fillStyle = 'rgba(15, 23, 42, 0.52)';
  ctx.fillRect(0, 0, cw, ry);
  ctx.fillRect(0, ry + rh, cw, ch - (ry + rh));
  ctx.fillRect(0, ry, rx, rh);
  ctx.fillRect(rx + rw, ry, cw - (rx + rw), rh);

  // Crop border & rule-of-thirds guides
  ctx.strokeStyle = '#38bdf8';
  ctx.lineWidth = 2;
  ctx.strokeRect(rx, ry, rw, rh);

  ctx.strokeStyle = 'rgba(255, 255, 255, 0.45)';
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.moveTo(rx + rw / 3, ry); ctx.lineTo(rx + rw / 3, ry + rh);
  ctx.moveTo(rx + (2 * rw) / 3, ry); ctx.lineTo(rx + (2 * rw) / 3, ry + rh);
  ctx.moveTo(rx, ry + rh / 3); ctx.lineTo(rx + rw, ry + rh / 3);
  ctx.moveTo(rx, ry + (2 * rh) / 3); ctx.lineTo(rx + rw, ry + (2 * rh) / 3);
  ctx.stroke();

  // Bottom-right resize handle
  ctx.fillStyle = '#2563eb';
  ctx.strokeStyle = '#ffffff';
  ctx.lineWidth = 2;
  ctx.fillRect(rx + rw - 8, ry + rh - 8, 14, 14);
  ctx.strokeRect(rx + rw - 8, ry + rh - 8, 14, 14);

  ppCropInfo.textContent = `Crop: ${pp.crop.w} × ${pp.crop.h} px`;
}

function getCanvasPoint(canvas, clientX, clientY) {
  const rect = canvas.getBoundingClientRect();
  return {
    x: ((clientX - rect.left) / rect.width) * canvas.width,
    y: ((clientY - rect.top) / rect.height) * canvas.height
  };
}

ppCropCanvas.addEventListener('pointerdown', (e) => {
  if (!pp.bitmap) return;
  const scale = ppCropCanvas.width / pp.origW;
  const pt = getCanvasPoint(ppCropCanvas, e.clientX, e.clientY);
  const rx = pp.crop.x * scale;
  const ry = pp.crop.y * scale;
  const rw = pp.crop.w * scale;
  const rh = pp.crop.h * scale;

  const nearHandle = Math.abs(pt.x - (rx + rw)) <= 16 && Math.abs(pt.y - (ry + rh)) <= 16;
  const inside = pt.x >= rx && pt.x <= rx + rw && pt.y >= ry && pt.y <= ry + rh;

  if (nearHandle) {
    pp.dragMode = 'se';
  } else if (inside) {
    pp.dragMode = 'move';
  } else {
    return;
  }
  pp.dragStart = {
    mx: pt.x / scale,
    my: pt.y / scale,
    x: pp.crop.x,
    y: pp.crop.y,
    w: pp.crop.w,
    h: pp.crop.h
  };
  ppCropCanvas.setPointerCapture(e.pointerId);
});

ppCropCanvas.addEventListener('pointermove', (e) => {
  if (!pp.dragMode || !pp.bitmap) return;
  const scale = ppCropCanvas.width / pp.origW;
  const pt = getCanvasPoint(ppCropCanvas, e.clientX, e.clientY);
  const mx = pt.x / scale;
  const my = pt.y / scale;
  const dx = mx - pp.dragStart.mx;
  const dy = my - pp.dragStart.my;

  if (pp.dragMode === 'move') {
    const nx = Math.max(0, Math.min(pp.origW - pp.crop.w, Math.round(pp.dragStart.x + dx)));
    const ny = Math.max(0, Math.min(pp.origH - pp.crop.h, Math.round(pp.dragStart.y + dy)));
    pp.crop.x = nx;
    pp.crop.y = ny;
  } else if (pp.dragMode === 'se') {
    const aspect = getPassportTargetAspect();
    let nw = Math.max(40, pp.dragStart.w + dx);
    let nh = nw / aspect;
    if (pp.dragStart.x + nw > pp.origW) {
      nw = pp.origW - pp.dragStart.x;
      nh = nw / aspect;
    }
    if (pp.dragStart.y + nh > pp.origH) {
      nh = pp.origH - pp.dragStart.y;
      nw = nh * aspect;
    }
    if (nw >= 30 && nh >= 30) {
      pp.crop.w = Math.round(nw);
      pp.crop.h = Math.round(nh);
    }
  }
  drawPassportCropCanvas();
});

ppCropCanvas.addEventListener('pointerup', () => {
  pp.dragMode = null;
});

ppPreset.addEventListener('change', () => {
  ppCustomDims.classList.toggle('hidden', ppPreset.value !== '2');
  resetPassportCropBox();
});
ppCustomW.addEventListener('input', resetPassportCropBox);
ppCustomH.addEventListener('input', resetPassportCropBox);
ppResetCropBtn.addEventListener('click', resetPassportCropBox);

bindDropzone(ppDropzone, ppFileInput, async (files) => {
  clearError();
  const file = files[0];
  const errMsg = validateImageFile(file);
  if (errMsg) return showError(errMsg);

  try {
    setLoading(true, 'Reading image in C++ WebAssembly...');
    const bytes = await readFileBytes(file);
    const info = withWasmInput(bytes, (ptr, len) =>
      consumeWasmResult(wasm.inspectImage(ptr, len), 'image/jpeg')
    );

    if (pp.bitmap) pp.bitmap.close();
    const previewBlob = new Blob([bytes], { type: file.type || 'image/jpeg' });
    pp.bitmap = await createImageBitmap(previewBlob);
    pp.bytes = bytes;
    pp.fileName = file.name;
    pp.origW = info.width;
    pp.origH = info.height;

    ppMeta.textContent = `${file.name} • ${info.width} × ${info.height} px • ${formatBytes(bytes.length)}`;
    ppMeta.classList.remove('hidden');
    ppPlaceholder.classList.add('hidden');
    ppCropCanvas.classList.remove('hidden');
    ppResetCropBtn.disabled = false;
    ppGenerateBtn.disabled = false;
    resetPassportCropBox();
  } catch (err) {
    showError(err.message || 'Failed to load passport photo.');
  } finally {
    setLoading(false);
  }
});

ppGenerateBtn.addEventListener('click', () => {
  if (!pp.bytes) return;
  clearError();
  const presetId = Number(ppPreset.value);
  const bgColor = document.querySelector('input[name="ppBg"]:checked')?.value || 'white';
  const sheetMode = Number(ppSheetMode.value);

  setTimeout(() => {
    try {
      setLoading(true, 'Generating 300 DPI passport photo in C++...');
      const result = withWasmInput(pp.bytes, (ptr, len) => {
        if (presetId === 2) {
          const cw = Number(ppCustomW.value);
          const ch = Number(ppCustomH.value);
          return consumeWasmResult(
            wasm.makePassportCustom(
              ptr, len, cw, ch,
              pp.crop.x, pp.crop.y, pp.crop.w, pp.crop.h,
              bgColor, sheetMode
            ),
            'image/jpeg'
          );
        }
        return consumeWasmResult(
          wasm.makePassport(
            ptr, len, presetId,
            pp.crop.x, pp.crop.y, pp.crop.w, pp.crop.h,
            bgColor, sheetMode
          ),
          'image/jpeg'
        );
      });

      if (pp.resultUrl) URL.revokeObjectURL(pp.resultUrl);
      pp.resultUrl = URL.createObjectURL(result.blob);
      ppResultImg.src = pp.resultUrl;
      ppResultImg.classList.remove('hidden');
      ppResultPlaceholder.classList.add('hidden');

      const sheetLabel = sheetMode === 0 ? '1 photo' : `${result.extra} photos on sheet`;
      ppResultStats.textContent = `${result.width} × ${result.height} px (300 DPI) • ${sheetLabel}`;
      ppDownloadMeta.textContent = `Original: ${formatBytes(result.originalSize)} → Output: ${formatBytes(result.newSize)}`;
      ppDownloadLink.href = pp.resultUrl;
      ppDownloadLink.download = sheetMode === 0 ? 'pictools-passport.jpg' : 'pictools-passport-sheet.jpg';
      ppDownloadBar.classList.remove('hidden');
    } catch (err) {
      showError(err.message || 'Passport generation failed.');
    } finally {
      setLoading(false);
    }
  }, 15);
});

// ============================================================================
// TAB 2: IMAGE EDITOR
// ============================================================================

const ed = {
  bytes: null,
  fileName: '',
  origW: 0,
  origH: 0,
  logicalW: 0,
  logicalH: 0,
  opsStack: [],
  cropMode: false,
  cropRect: null, // In preview canvas coordinates
  cropDragging: false,
  cropStart: { x: 0, y: 0 },
  previewBitmap: null,
  debounceTimer: null
};

const edDropzone = document.getElementById('edDropzone');
const edFileInput = document.getElementById('edFileInput');
const edMeta = document.getElementById('edMeta');
const edCustomAngle = document.getElementById('edCustomAngle');
const edApplyAngleBtn = document.getElementById('edApplyAngleBtn');
const edToggleCropBtn = document.getElementById('edToggleCropBtn');
const edApplyCropBtn = document.getElementById('edApplyCropBtn');
const edCancelCropBtn = document.getElementById('edCancelCropBtn');
const edCropCoords = document.getElementById('edCropCoords');
const edResizeW = document.getElementById('edResizeW');
const edResizeH = document.getElementById('edResizeH');
const edKeepAspect = document.getElementById('edKeepAspect');
const edApplyResizeBtn = document.getElementById('edApplyResizeBtn');
const edBrightness = document.getElementById('edBrightness');
const edContrast = document.getElementById('edContrast');
const edSaturation = document.getElementById('edSaturation');
const edBrightnessVal = document.getElementById('edBrightnessVal');
const edContrastVal = document.getElementById('edContrastVal');
const edSaturationVal = document.getElementById('edSaturationVal');
const edGrayscale = document.getElementById('edGrayscale');
const edSepia = document.getElementById('edSepia');
const edBlur = document.getElementById('edBlur');
const edBlurVal = document.getElementById('edBlurVal');
const edSharpen = document.getElementById('edSharpen');
const edSharpenVal = document.getElementById('edSharpenVal');
const edFormat = document.getElementById('edFormat');
const edUndoBtn = document.getElementById('edUndoBtn');
const edResetBtn = document.getElementById('edResetBtn');
const edPreviewCanvas = document.getElementById('edPreviewCanvas');
const edPlaceholder = document.getElementById('edPlaceholder');
const edLiveStats = document.getElementById('edLiveStats');
const edDownloadBar = document.getElementById('edDownloadBar');
const edDownloadMeta = document.getElementById('edDownloadMeta');
const edDownloadBtn = document.getElementById('edDownloadBtn');

function setEditorControlsEnabled(enabled) {
  document.querySelectorAll('.ed-action').forEach((b) => { b.disabled = !enabled; });
  edApplyAngleBtn.disabled = !enabled;
  edToggleCropBtn.disabled = !enabled;
  edResizeW.disabled = !enabled;
  edResizeH.disabled = !enabled;
  edApplyResizeBtn.disabled = !enabled;
  edBrightness.disabled = !enabled;
  edContrast.disabled = !enabled;
  edSaturation.disabled = !enabled;
  edGrayscale.disabled = !enabled;
  edSepia.disabled = !enabled;
  edBlur.disabled = !enabled;
  edSharpen.disabled = !enabled;
  edUndoBtn.disabled = !enabled || ed.opsStack.length === 0;
  edResetBtn.disabled = !enabled;
}

function buildEditorPayload(maxPreviewDim) {
  const ops = [...ed.opsStack];

  const b = Number(edBrightness.value);
  const c = Number(edContrast.value);
  const s = Number(edSaturation.value);
  if (b !== 0 || c !== 0 || s !== 0) {
    ops.push({ op: 'bcs', brightness: b, contrast: c, saturation: s });
  }
  if (edGrayscale.checked) ops.push({ op: 'grayscale', enabled: true });
  if (edSepia.checked) ops.push({ op: 'sepia', enabled: true });
  const blur = Number(edBlur.value);
  if (blur > 0) ops.push({ op: 'blur', radius: blur });
  const sharpen = Number(edSharpen.value);
  if (sharpen > 0) ops.push({ op: 'sharpen', strength: sharpen });

  return JSON.stringify({
    format: edFormat.value,
    quality: 92,
    maxPreviewDim,
    operations: ops
  });
}

async function runEditorPreview() {
  if (!ed.bytes) return;
  clearError();
  try {
    const format = edFormat.value;
    const mime = format === 'png' ? 'image/png' : 'image/jpeg';

    // Query full logical dimensions only when geometric ops exist, or compute directly
    const payload = buildEditorPayload(1000);
    const result = withWasmInput(ed.bytes, (ptr, len) =>
      consumeWasmResult(wasm.editImage(ptr, len, payload), mime)
    );

    // If image was downscaled for preview, also query logical dimensions if needed
    let fullW = result.width;
    let fullH = result.height;
    if (Math.max(ed.origW, ed.origH) > 1000 || ed.opsStack.length > 0) {
      const geoOnly = JSON.stringify({
        format: 'jpg',
        quality: 60,
        maxPreviewDim: 0,
        operations: ed.opsStack
      });
      if (ed.opsStack.length === 0) {
        fullW = ed.origW;
        fullH = ed.origH;
      } else {
        const geoRes = withWasmInput(ed.bytes, (ptr, len) =>
          consumeWasmResult(wasm.editImage(ptr, len, geoOnly), 'image/jpeg')
        );
        fullW = geoRes.width;
        fullH = geoRes.height;
      }
    }
    ed.logicalW = fullW;
    ed.logicalH = fullH;
    edResizeW.value = fullW;
    edResizeH.value = fullH;

    if (ed.previewBitmap) ed.previewBitmap.close();
    ed.previewBitmap = await createImageBitmap(result.blob);
    drawEditorCanvas();

    edPlaceholder.classList.add('hidden');
    edPreviewCanvas.classList.remove('hidden');
    edLiveStats.textContent = `${fullW} × ${fullH} px • Preview: ${formatBytes(result.newSize)}`;
    edDownloadMeta.textContent = `Original: ${formatBytes(ed.bytes.length)} • Output dims: ${fullW} × ${fullH} px`;
    edDownloadBar.classList.remove('hidden');
    edUndoBtn.disabled = ed.opsStack.length === 0;
  } catch (err) {
    showError(err.message || 'Failed to update image preview.');
  }
}

function scheduleEditorPreview() {
  clearTimeout(ed.debounceTimer);
  ed.debounceTimer = setTimeout(runEditorPreview, 80);
}

function drawEditorCanvas() {
  if (!ed.previewBitmap) return;
  edPreviewCanvas.width = ed.previewBitmap.width;
  edPreviewCanvas.height = ed.previewBitmap.height;
  const ctx = edPreviewCanvas.getContext('2d');
  ctx.clearRect(0, 0, edPreviewCanvas.width, edPreviewCanvas.height);
  ctx.drawImage(ed.previewBitmap, 0, 0);

  if (ed.cropMode && ed.cropRect) {
    const { x, y, w, h } = ed.cropRect;
    ctx.fillStyle = 'rgba(15, 23, 42, 0.45)';
    ctx.fillRect(0, 0, edPreviewCanvas.width, y);
    ctx.fillRect(0, y + h, edPreviewCanvas.width, edPreviewCanvas.height - (y + h));
    ctx.fillRect(0, y, x, h);
    ctx.fillRect(x + w, y, edPreviewCanvas.width - (x + w), h);
    ctx.strokeStyle = '#38bdf8';
    ctx.lineWidth = 2;
    ctx.strokeRect(x, y, w, h);
  }
}

bindDropzone(edDropzone, edFileInput, async (files) => {
  clearError();
  const file = files[0];
  const errMsg = validateImageFile(file);
  if (errMsg) return showError(errMsg);

  try {
    setLoading(true, 'Loading image into C++ editor...');
    const bytes = await readFileBytes(file);
    const info = withWasmInput(bytes, (ptr, len) =>
      consumeWasmResult(wasm.inspectImage(ptr, len), 'image/jpeg')
    );

    ed.bytes = bytes;
    ed.fileName = file.name;
    ed.origW = info.width;
    ed.origH = info.height;
    ed.logicalW = info.width;
    ed.logicalH = info.height;
    ed.opsStack = [];
    resetSlidersAndFilters();
    exitEditorCropMode();

    edMeta.textContent = `${file.name} • ${info.width} × ${info.height} px • ${formatBytes(bytes.length)}`;
    edMeta.classList.remove('hidden');
    setEditorControlsEnabled(true);
    await runEditorPreview();
  } catch (err) {
    showError(err.message || 'Failed to open image.');
  } finally {
    setLoading(false);
  }
});

function resetSlidersAndFilters() {
  edBrightness.value = 0; edBrightnessVal.textContent = '0';
  edContrast.value = 0; edContrastVal.textContent = '0';
  edSaturation.value = 0; edSaturationVal.textContent = '0';
  edGrayscale.checked = false;
  edSepia.checked = false;
  edBlur.value = 0; edBlurVal.textContent = '0';
  edSharpen.value = 0; edSharpenVal.textContent = '0.0';
}

document.querySelectorAll('.ed-action').forEach((btn) => {
  btn.addEventListener('click', () => {
    if (!ed.bytes) return;
    const op = btn.dataset.op;
    if (op === 'rotLeft') ed.opsStack.push({ op: 'rotate', angle: -90 });
    else if (op === 'rotRight') ed.opsStack.push({ op: 'rotate', angle: 90 });
    else if (op === 'flipH') ed.opsStack.push({ op: 'flipH' });
    else if (op === 'flipV') ed.opsStack.push({ op: 'flipV' });
    exitEditorCropMode();
    runEditorPreview();
  });
});

edApplyAngleBtn.addEventListener('click', () => {
  if (!ed.bytes) return;
  const angle = Number(edCustomAngle.value);
  if (!Number.isFinite(angle) || angle === 0) return;
  ed.opsStack.push({ op: 'rotate', angle });
  exitEditorCropMode();
  runEditorPreview();
});

// Interactive Crop in Editor
function exitEditorCropMode() {
  ed.cropMode = false;
  ed.cropRect = null;
  ed.cropDragging = false;
  edToggleCropBtn.classList.remove('hidden');
  edApplyCropBtn.classList.add('hidden');
  edCancelCropBtn.classList.add('hidden');
  edCropCoords.textContent = 'Click "Select Crop Area" and drag on the preview.';
  drawEditorCanvas();
}

edToggleCropBtn.addEventListener('click', () => {
  if (!ed.previewBitmap) return;
  ed.cropMode = true;
  ed.cropRect = {
    x: Math.round(edPreviewCanvas.width * 0.1),
    y: Math.round(edPreviewCanvas.height * 0.1),
    w: Math.round(edPreviewCanvas.width * 0.8),
    h: Math.round(edPreviewCanvas.height * 0.8)
  };
  edToggleCropBtn.classList.add('hidden');
  edApplyCropBtn.classList.remove('hidden');
  edCancelCropBtn.classList.remove('hidden');
  edCropCoords.textContent = 'Drag across the preview to mark your crop area.';
  drawEditorCanvas();
});

edCancelCropBtn.addEventListener('click', exitEditorCropMode);

edPreviewCanvas.addEventListener('pointerdown', (e) => {
  if (!ed.cropMode) return;
  const pt = getCanvasPoint(edPreviewCanvas, e.clientX, e.clientY);
  ed.cropDragging = true;
  ed.cropStart = pt;
  ed.cropRect = { x: pt.x, y: pt.y, w: 1, h: 1 };
  edPreviewCanvas.setPointerCapture(e.pointerId);
});

edPreviewCanvas.addEventListener('pointermove', (e) => {
  if (!ed.cropMode || !ed.cropDragging) return;
  const pt = getCanvasPoint(edPreviewCanvas, e.clientX, e.clientY);
  const cx = Math.max(0, Math.min(edPreviewCanvas.width, pt.x));
  const cy = Math.max(0, Math.min(edPreviewCanvas.height, pt.y));
  const x = Math.min(ed.cropStart.x, cx);
  const y = Math.min(ed.cropStart.y, cy);
  const w = Math.max(4, Math.abs(cx - ed.cropStart.x));
  const h = Math.max(4, Math.abs(cy - ed.cropStart.y));
  ed.cropRect = { x, y, w, h };

  const sx = ed.logicalW / edPreviewCanvas.width;
  const sy = ed.logicalH / edPreviewCanvas.height;
  edCropCoords.textContent = `Selection: ${Math.round(w * sx)} × ${Math.round(h * sy)} px`;
  drawEditorCanvas();
});

edPreviewCanvas.addEventListener('pointerup', () => {
  ed.cropDragging = false;
});

edApplyCropBtn.addEventListener('click', () => {
  if (!ed.cropRect || !ed.previewBitmap) return;
  const sx = ed.logicalW / edPreviewCanvas.width;
  const sy = ed.logicalH / edPreviewCanvas.height;
  const x = Math.max(0, Math.round(ed.cropRect.x * sx));
  const y = Math.max(0, Math.round(ed.cropRect.y * sy));
  const w = Math.max(1, Math.round(ed.cropRect.w * sx));
  const h = Math.max(1, Math.round(ed.cropRect.h * sy));
  ed.opsStack.push({ op: 'crop', x, y, w, h });
  exitEditorCropMode();
  runEditorPreview();
});

// Resize with optional aspect lock
edResizeW.addEventListener('input', () => {
  if (edKeepAspect.checked && ed.logicalW > 0 && ed.logicalH > 0) {
    const w = Number(edResizeW.value);
    if (w > 0) edResizeH.value = Math.max(1, Math.round((w * ed.logicalH) / ed.logicalW));
  }
});
edResizeH.addEventListener('input', () => {
  if (edKeepAspect.checked && ed.logicalW > 0 && ed.logicalH > 0) {
    const h = Number(edResizeH.value);
    if (h > 0) edResizeW.value = Math.max(1, Math.round((h * ed.logicalW) / ed.logicalH));
  }
});

edApplyResizeBtn.addEventListener('click', () => {
  if (!ed.bytes) return;
  const w = Math.round(Number(edResizeW.value));
  const h = Math.round(Number(edResizeH.value));
  if (!w || !h || w <= 0 || h <= 0 || w > 10000 || h > 10000) {
    return showError('Resize width and height must be between 1 and 10000 px.');
  }
  ed.opsStack.push({ op: 'resize', w, h });
  exitEditorCropMode();
  runEditorPreview();
});

// Sliders & Filters
[
  [edBrightness, edBrightnessVal, (v) => v],
  [edContrast, edContrastVal, (v) => v],
  [edSaturation, edSaturationVal, (v) => v],
  [edBlur, edBlurVal, (v) => v],
  [edSharpen, edSharpenVal, (v) => Number(v).toFixed(1)]
].forEach(([input, label, fmt]) => {
  input.addEventListener('input', () => {
    label.textContent = fmt(input.value);
    scheduleEditorPreview();
  });
});

edGrayscale.addEventListener('change', scheduleEditorPreview);
edSepia.addEventListener('change', scheduleEditorPreview);
edFormat.addEventListener('change', scheduleEditorPreview);

edUndoBtn.addEventListener('click', () => {
  if (ed.opsStack.length === 0) return;
  ed.opsStack.pop();
  exitEditorCropMode();
  runEditorPreview();
});

edResetBtn.addEventListener('click', () => {
  ed.opsStack = [];
  resetSlidersAndFilters();
  exitEditorCropMode();
  runEditorPreview();
});

edDownloadBtn.addEventListener('click', () => {
  if (!ed.bytes) return;
  clearError();
  const format = edFormat.value;
  const mime = format === 'png' ? 'image/png' : 'image/jpeg';
  const ext = format === 'png' ? 'png' : 'jpg';

  setTimeout(() => {
    try {
      setLoading(true, 'Rendering full-resolution image in C++...');
      const payload = buildEditorPayload(0);
      const result = withWasmInput(ed.bytes, (ptr, len) =>
        consumeWasmResult(wasm.editImage(ptr, len, payload), mime)
      );
      const url = URL.createObjectURL(result.blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = `pictools-edited.${ext}`;
      document.body.appendChild(a);
      a.click();
      a.remove();
      setTimeout(() => URL.revokeObjectURL(url), 2000);
    } catch (err) {
      showError(err.message || 'Full-resolution export failed.');
    } finally {
      setLoading(false);
    }
  }, 15);
});

// ============================================================================
// TAB 3: IMAGE SIZE REDUCER
// ============================================================================

const cp = {
  bytes: null,
  fileName: '',
  resultUrl: null
};

const cpDropzone = document.getElementById('cpDropzone');
const cpFileInput = document.getElementById('cpFileInput');
const cpMeta = document.getElementById('cpMeta');
const cpTargetKb = document.getElementById('cpTargetKb');
const cpCompressBtn = document.getElementById('cpCompressBtn');
const cpStatsGrid = document.getElementById('cpStatsGrid');
const cpStatOrig = document.getElementById('cpStatOrig');
const cpStatNew = document.getElementById('cpStatNew');
const cpStatSaved = document.getElementById('cpStatSaved');
const cpStatQuality = document.getElementById('cpStatQuality');
const cpDimsText = document.getElementById('cpDimsText');
const cpResultImg = document.getElementById('cpResultImg');
const cpPlaceholder = document.getElementById('cpPlaceholder');
const cpDownloadBar = document.getElementById('cpDownloadBar');
const cpDownloadMeta = document.getElementById('cpDownloadMeta');
const cpDownloadLink = document.getElementById('cpDownloadLink');

document.querySelectorAll('.preset-chip').forEach((chip) => {
  chip.addEventListener('click', () => {
    cpTargetKb.value = chip.dataset.kb;
  });
});

bindDropzone(cpDropzone, cpFileInput, async (files) => {
  clearError();
  const file = files[0];
  const errMsg = validateImageFile(file);
  if (errMsg) return showError(errMsg);

  try {
    const bytes = await readFileBytes(file);
    const info = withWasmInput(bytes, (ptr, len) =>
      consumeWasmResult(wasm.inspectImage(ptr, len), 'image/jpeg')
    );
    cp.bytes = bytes;
    cp.fileName = file.name;
    cpMeta.textContent = `${file.name} • ${info.width} × ${info.height} px • ${formatBytes(bytes.length)}`;
    cpMeta.classList.remove('hidden');
    cpCompressBtn.disabled = false;
  } catch (err) {
    showError(err.message || 'Failed to inspect image.');
  }
});

cpCompressBtn.addEventListener('click', () => {
  if (!cp.bytes) return;
  clearError();
  const targetKb = Math.round(Number(cpTargetKb.value));
  if (!Number.isFinite(targetKb) || targetKb < 1 || targetKb > 20480) {
    return showError('Please enter a target size between 1 KB and 20480 KB.');
  }

  setTimeout(() => {
    try {
      setLoading(true, `Running C++ binary search for <= ${targetKb} KB...`);
      const result = withWasmInput(cp.bytes, (ptr, len) =>
        consumeWasmResult(wasm.compressToKb(ptr, len, targetKb), 'image/jpeg')
      );

      if (cp.resultUrl) URL.revokeObjectURL(cp.resultUrl);
      cp.resultUrl = URL.createObjectURL(result.blob);
      cpResultImg.src = cp.resultUrl;
      cpResultImg.classList.remove('hidden');
      cpPlaceholder.classList.add('hidden');

      const savedPct = result.originalSize > 0
        ? ((1 - result.newSize / result.originalSize) * 100)
        : 0;

      cpStatOrig.textContent = formatBytes(result.originalSize);
      cpStatNew.textContent = formatBytes(result.newSize);
      cpStatSaved.textContent = savedPct >= 0
        ? `${savedPct.toFixed(1)}% saved`
        : `+${Math.abs(savedPct).toFixed(1)}%`;
      cpStatQuality.textContent = `Q = ${result.quality}`;
      cpStatsGrid.classList.remove('hidden');

      cpDimsText.textContent = `Output: ${result.width} × ${result.height} px`;
      cpDownloadMeta.textContent = `Original: ${formatBytes(result.originalSize)} → New: ${formatBytes(result.newSize)} (${savedPct.toFixed(1)}% smaller)`;
      cpDownloadLink.href = cp.resultUrl;
      cpDownloadBar.classList.remove('hidden');
    } catch (err) {
      showError(err.message || 'Compression failed.');
    } finally {
      setLoading(false);
    }
  }, 15);
});

// ============================================================================
// TAB 4: IMAGE TO PDF
// ============================================================================

const pdfState = {
  items: [], // { id, name, bytes, width, height, thumbUrl }
  nextId: 1,
  resultUrl: null
};

const pdfDropzone = document.getElementById('pdfDropzone');
const pdfFileInput = document.getElementById('pdfFileInput');
const pdfPageSize = document.getElementById('pdfPageSize');
const pdfOrientation = document.getElementById('pdfOrientation');
const pdfMargin = document.getElementById('pdfMargin');
const pdfClearBtn = document.getElementById('pdfClearBtn');
const pdfGenerateBtn = document.getElementById('pdfGenerateBtn');
const pdfCount = document.getElementById('pdfCount');
const pdfTotalInputSize = document.getElementById('pdfTotalInputSize');
const pdfPageList = document.getElementById('pdfPageList');
const pdfPreviewWrap = document.getElementById('pdfPreviewWrap');
const pdfPreviewFrame = document.getElementById('pdfPreviewFrame');
const pdfResultMeta = document.getElementById('pdfResultMeta');
const pdfDownloadBar = document.getElementById('pdfDownloadBar');
const pdfDownloadMeta = document.getElementById('pdfDownloadMeta');
const pdfDownloadLink = document.getElementById('pdfDownloadLink');

pdfPageSize.addEventListener('change', () => {
  pdfOrientation.disabled = pdfPageSize.value === 'fit';
});

function renderPdfList() {
  pdfCount.textContent = String(pdfState.items.length);
  const totalBytes = pdfState.items.reduce((acc, it) => acc + it.bytes.length, 0);
  pdfTotalInputSize.textContent = pdfState.items.length > 0 ? `Total input: ${formatBytes(totalBytes)}` : '';
  pdfClearBtn.disabled = pdfState.items.length === 0;
  pdfGenerateBtn.disabled = pdfState.items.length === 0;

  if (pdfState.items.length === 0) {
    pdfPageList.innerHTML = '<li class="empty-stage">Add images to arrange your PDF pages. Use &uarr; / &darr; to reorder.</li>';
    return;
  }

  pdfPageList.innerHTML = '';
  pdfState.items.forEach((item, idx) => {
    const li = document.createElement('li');
    li.className = 'pdf-item';

    const img = document.createElement('img');
    img.className = 'pdf-thumb';
    img.src = item.thumbUrl;
    img.alt = item.name;

    const info = document.createElement('div');
    info.className = 'pdf-info';
    const title = document.createElement('span');
    title.className = 'pdf-name';
    title.textContent = `${idx + 1}. ${item.name}`;
    const sub = document.createElement('span');
    sub.className = 'pdf-sub';
    sub.textContent = `${item.width} × ${item.height} px • ${formatBytes(item.bytes.length)}`;
    info.append(title, sub);

    const actions = document.createElement('div');
    actions.className = 'pdf-actions';

    const upBtn = document.createElement('button');
    upBtn.type = 'button';
    upBtn.className = 'btn-mini';
    upBtn.textContent = '↑';
    upBtn.title = 'Move up';
    upBtn.disabled = idx === 0;
    upBtn.addEventListener('click', () => {
      [pdfState.items[idx - 1], pdfState.items[idx]] = [pdfState.items[idx], pdfState.items[idx - 1]];
      renderPdfList();
    });

    const downBtn = document.createElement('button');
    downBtn.type = 'button';
    downBtn.className = 'btn-mini';
    downBtn.textContent = '↓';
    downBtn.title = 'Move down';
    downBtn.disabled = idx === pdfState.items.length - 1;
    downBtn.addEventListener('click', () => {
      [pdfState.items[idx], pdfState.items[idx + 1]] = [pdfState.items[idx + 1], pdfState.items[idx]];
      renderPdfList();
    });

    const delBtn = document.createElement('button');
    delBtn.type = 'button';
    delBtn.className = 'btn-mini danger';
    delBtn.textContent = '×';
    delBtn.title = 'Remove';
    delBtn.addEventListener('click', () => {
      URL.revokeObjectURL(item.thumbUrl);
      pdfState.items.splice(idx, 1);
      renderPdfList();
    });

    actions.append(upBtn, downBtn, delBtn);
    li.append(img, info, actions);
    pdfPageList.appendChild(li);
  });
}

bindDropzone(pdfDropzone, pdfFileInput, async (fileList) => {
  clearError();
  const files = Array.from(fileList);
  try {
    setLoading(true, 'Validating images...');
    for (const file of files) {
      const errMsg = validateImageFile(file);
      if (errMsg) {
        showError(errMsg);
        continue;
      }
      const bytes = await readFileBytes(file);
      const info = withWasmInput(bytes, (ptr, len) =>
        consumeWasmResult(wasm.inspectImage(ptr, len), 'image/jpeg')
      );
      const thumbUrl = URL.createObjectURL(new Blob([bytes], { type: file.type || 'image/jpeg' }));
      pdfState.items.push({
        id: pdfState.nextId++,
        name: file.name,
        bytes,
        width: info.width,
        height: info.height,
        thumbUrl
      });
    }
    renderPdfList();
  } catch (err) {
    showError(err.message || 'Failed to add image(s).');
  } finally {
    setLoading(false);
  }
});

pdfClearBtn.addEventListener('click', () => {
  pdfState.items.forEach((it) => URL.revokeObjectURL(it.thumbUrl));
  pdfState.items = [];
  if (pdfState.resultUrl) {
    URL.revokeObjectURL(pdfState.resultUrl);
    pdfState.resultUrl = null;
  }
  pdfPreviewWrap.classList.add('hidden');
  pdfDownloadBar.classList.add('hidden');
  renderPdfList();
});

pdfGenerateBtn.addEventListener('click', () => {
  if (pdfState.items.length === 0) return;
  clearError();
  const pageSize = pdfPageSize.value;
  const orientation = pdfOrientation.value;
  const marginMm = Math.max(0, Math.min(50, Number(pdfMargin.value) || 0));

  setTimeout(() => {
    const allocatedPtrs = [];
    const lengths = [];
    try {
      setLoading(true, `Building ${pdfState.items.length}-page PDF in C++...`);
      for (const item of pdfState.items) {
        const ptr = wasm.allocBuffer(item.bytes.length);
        if (!ptr) throw new Error('Out of WASM memory allocating PDF input page.');
        wasm.HEAPU8.set(item.bytes, ptr);
        allocatedPtrs.push(ptr);
        lengths.push(item.bytes.length);
      }

      const result = consumeWasmResult(
        wasm.imagesToPdf(allocatedPtrs, lengths, pageSize, orientation, marginMm),
        'application/pdf'
      );

      if (pdfState.resultUrl) URL.revokeObjectURL(pdfState.resultUrl);
      pdfState.resultUrl = URL.createObjectURL(result.blob);
      pdfPreviewFrame.src = pdfState.resultUrl;
      pdfPreviewWrap.classList.remove('hidden');

      pdfResultMeta.textContent = `${result.extra} page(s) • ${formatBytes(result.newSize)}`;
      pdfDownloadMeta.textContent = `Merged PDF ready: ${result.extra} page(s), ${formatBytes(result.newSize)}`;
      pdfDownloadLink.href = pdfState.resultUrl;
      pdfDownloadBar.classList.remove('hidden');
    } catch (err) {
      showError(err.message || 'PDF generation failed.');
    } finally {
      for (const p of allocatedPtrs) {
        wasm.freeBuffer(p);
      }
      setLoading(false);
    }
  }, 15);
});

// ============================================================================
// TAB 5: BACKGROUND REMOVER
// ============================================================================

const bgState = {
  bytes: null,
  fileName: '',
  origW: 0,
  origH: 0,
  origUrl: null,
  resultUrl: null,
  debounceTimer: null,
  segmenter: null,
  segmenterPromise: null,
  mlMaskBytes: null,
  mlMaskW: 0,
  mlMaskH: 0
};

const bgDropzone = document.getElementById('bgDropzone');
const bgFileInput = document.getElementById('bgFileInput');
const bgUploadBtn = document.getElementById('bgUploadBtn');
const bgMeta = document.getElementById('bgMeta');
const bgSensitivity = document.getElementById('bgSensitivity');
const bgSensitivityVal = document.getElementById('bgSensitivityVal');
const bgRefine = document.getElementById('bgRefine');
const bgRefineVal = document.getElementById('bgRefineVal');
const bgCustomHex = document.getElementById('bgCustomHex');
const bgRunBtn = document.getElementById('bgRunBtn');
const bgOrigImg = document.getElementById('bgOrigImg');
const bgOrigPlaceholder = document.getElementById('bgOrigPlaceholder');
const bgOrigDims = document.getElementById('bgOrigDims');
const bgResultImg = document.getElementById('bgResultImg');
const bgResultPlaceholder = document.getElementById('bgResultPlaceholder');
const bgResultStats = document.getElementById('bgResultStats');
const bgDownloadBar = document.getElementById('bgDownloadBar');
const bgDownloadMeta = document.getElementById('bgDownloadMeta');
const bgDownloadLink = document.getElementById('bgDownloadLink');

function getSelectedBgFill() {
  const chosen = document.querySelector('input[name="bgFill"]:checked')?.value || 'transparent';
  if (chosen === 'custom') return bgCustomHex.value || '#ffffff';
  return chosen;
}

async function getMlSegmenter() {
  if (bgState.segmenter) return bgState.segmenter;
  if (!bgState.segmenterPromise) {
    bgState.segmenterPromise = (async () => {
      const { FilesetResolver, ImageSegmenter } = await import('./ml/vision_bundle.mjs');
      const vision = await FilesetResolver.forVisionTasks('./ml/wasm');
      const seg = await ImageSegmenter.createFromOptions(vision, {
        baseOptions: {
          modelAssetPath: './ml/selfie_segmenter.tflite',
          delegate: 'CPU'
        },
        runningMode: 'IMAGE',
        outputCategoryMask: false,
        outputConfidenceMasks: true
      });
      bgState.segmenter = seg;
      return seg;
    })();
  }
  return bgState.segmenterPromise;
}

async function computePrimaryMlMask(bytes, mimeType) {
  const seg = await getMlSegmenter();
  const bitmap = await createImageBitmap(new Blob([bytes], { type: mimeType || 'image/jpeg' }));
  try {
    const maxMlDim = 640;
    const scale = Math.min(1, maxMlDim / Math.max(bitmap.width, bitmap.height));
    const mw = Math.max(16, Math.round(bitmap.width * scale));
    const mh = Math.max(16, Math.round(bitmap.height * scale));

    const canvas = document.createElement('canvas');
    canvas.width = mw;
    canvas.height = mh;
    const ctx = canvas.getContext('2d');
    ctx.drawImage(bitmap, 0, 0, mw, mh);

    const segResult = seg.segment(canvas);
    try {
      const masks = segResult.confidenceMasks || [];
      if (masks.length === 0) return null;

      let fgIdx = 0;
      if (masks.length > 1) {
        const labels = typeof seg.getLabels === 'function' ? seg.getLabels() : [];
        const found = labels.findIndex((l) => {
          const s = String(l).toLowerCase();
          return s.includes('selfie') || s.includes('person') || s.includes('foreground');
        });
        fgIdx = found >= 0 ? found : 1;
      }

      const confMask = masks[fgIdx];
      const floats = confMask.getAsFloat32Array();
      const maskBytes = new Uint8Array(floats.length);
      for (let i = 0; i < floats.length; i++) {
        maskBytes[i] = Math.max(0, Math.min(255, Math.round(floats[i] * 255)));
      }
      return { bytes: maskBytes, width: confMask.width, height: confMask.height };
    } finally {
      segResult.close();
    }
  } finally {
    bitmap.close();
  }
}

function runBackgroundRemoval() {
  if (!bgState.bytes) return;
  clearError();
  const sensitivity = Number(bgSensitivity.value);
  const refineTolerance = Number(bgRefine.value);
  const bgColor = getSelectedBgFill();

  setTimeout(() => {
    try {
      setLoading(true, 'Refining ML mask with C++ Lab, Texture & GrabCut...');
      const result = withWasmInput(bgState.bytes, (imgPtr, imgLen) => {
        if (bgState.mlMaskBytes && bgState.mlMaskW > 0 && bgState.mlMaskH > 0) {
          const maskPtr = wasm.allocBuffer(bgState.mlMaskBytes.length);
          if (!maskPtr) throw new Error('Out of WASM memory for ML mask.');
          try {
            wasm.HEAPU8.set(bgState.mlMaskBytes, maskPtr);
            return consumeWasmResult(
              wasm.removeBackgroundWithMask(
                imgPtr, imgLen,
                maskPtr, bgState.mlMaskBytes.length, bgState.mlMaskW, bgState.mlMaskH,
                sensitivity, refineTolerance, bgColor
              ),
              'image/png'
            );
          } finally {
            wasm.freeBuffer(maskPtr);
          }
        }
        return consumeWasmResult(wasm.removeBackground(imgPtr, imgLen, sensitivity, bgColor), 'image/png');
      });

      if (bgState.resultUrl) URL.revokeObjectURL(bgState.resultUrl);
      bgState.resultUrl = URL.createObjectURL(result.blob);
      bgResultImg.src = bgState.resultUrl;
      bgResultImg.classList.remove('hidden');
      bgResultPlaceholder.classList.add('hidden');

      const engineTag = bgState.mlMaskBytes ? 'ML + C++ Refined' : 'C++ Structural';
      bgResultStats.textContent = `${result.width} × ${result.height} px • ${formatBytes(result.newSize)} • ${engineTag}`;
      bgDownloadMeta.textContent = `Original: ${formatBytes(result.originalSize)} → PNG Output: ${formatBytes(result.newSize)}`;
      bgDownloadLink.href = bgState.resultUrl;
      bgDownloadLink.download = bgColor === 'transparent'
        ? 'pictools-bg-removed.png'
        : 'pictools-solid-bg.png';
      bgDownloadBar.classList.remove('hidden');
    } catch (err) {
      showError(err.message || 'Background removal failed.');
    } finally {
      setLoading(false);
    }
  }, 15);
}

bgUploadBtn.addEventListener('click', () => bgFileInput.click());

bindDropzone(bgDropzone, bgFileInput, async (files) => {
  clearError();
  const file = files[0];
  const errMsg = validateImageFile(file);
  if (errMsg) return showError(errMsg);

  try {
    setLoading(true, 'Running MediaPipe Selfie Segmentation...');
    const bytes = await readFileBytes(file);
    const info = withWasmInput(bytes, (ptr, len) =>
      consumeWasmResult(wasm.inspectImage(ptr, len), 'image/jpeg')
    );

    if (bgState.origUrl) URL.revokeObjectURL(bgState.origUrl);
    bgState.origUrl = URL.createObjectURL(new Blob([bytes], { type: file.type || 'image/jpeg' }));
    bgState.bytes = bytes;
    bgState.fileName = file.name;
    bgState.origW = info.width;
    bgState.origH = info.height;
    bgState.mlMaskBytes = null;
    bgState.mlMaskW = 0;
    bgState.mlMaskH = 0;

    try {
      const mlMask = await computePrimaryMlMask(bytes, file.type);
      if (mlMask) {
        bgState.mlMaskBytes = mlMask.bytes;
        bgState.mlMaskW = mlMask.width;
        bgState.mlMaskH = mlMask.height;
      }
    } catch (mlErr) {
      console.warn('ML segmentation unavailable, falling back to C++ structural prior:', mlErr);
    }

    bgOrigImg.src = bgState.origUrl;
    bgOrigImg.classList.remove('hidden');
    bgOrigPlaceholder.classList.add('hidden');
    bgOrigDims.textContent = `${info.width} × ${info.height} px`;

    bgMeta.textContent = `${file.name} • ${info.width} × ${info.height} px • ${formatBytes(bytes.length)}`;
    bgMeta.classList.remove('hidden');
    bgSensitivity.disabled = false;
    bgRefine.disabled = false;
    bgRunBtn.disabled = false;

    runBackgroundRemoval();
  } catch (err) {
    showError(err.message || 'Failed to load photo.');
  } finally {
    setLoading(false);
  }
});

bgSensitivity.addEventListener('input', () => {
  bgSensitivityVal.textContent = bgSensitivity.value;
});

bgSensitivity.addEventListener('change', () => {
  if (bgState.bytes) runBackgroundRemoval();
});

bgRefine.addEventListener('input', () => {
  bgRefineVal.textContent = bgRefine.value;
});

bgRefine.addEventListener('change', () => {
  if (bgState.bytes) runBackgroundRemoval();
});

document.querySelectorAll('input[name="bgFill"]').forEach((radio) => {
  radio.addEventListener('change', () => {
    if (bgState.bytes) runBackgroundRemoval();
  });
});

bgCustomHex.addEventListener('input', () => {
  const customRadio = document.querySelector('input[name="bgFill"][value="custom"]');
  if (customRadio) customRadio.checked = true;
  clearTimeout(bgState.debounceTimer);
  bgState.debounceTimer = setTimeout(() => {
    if (bgState.bytes) runBackgroundRemoval();
  }, 150);
});

bgRunBtn.addEventListener('click', runBackgroundRemoval);

// ============================================================================
// Initialize WebAssembly Module
// ============================================================================

async function initWasm() {
  try {
    wasm = await createPicToolsModule();
    wasmStatusEl.className = 'status-pill status-ready';
    wasmStatusEl.innerHTML = '<span>&#10003;</span><span>C++ WebAssembly engine ready (100% local)</span>';
  } catch (err) {
    wasmStatusEl.className = 'status-pill status-error';
    wasmStatusEl.textContent = 'Failed to load WebAssembly module. Serve over HTTP (not file://).';
    showError(`Could not initialize pictools.wasm: ${err.message}`);
  }
}

initWasm();
