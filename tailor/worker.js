// SPDX-License-Identifier: Zlib
// Web Worker for fauxmod tailor: selective FMOD HTML5 SDK .zip extraction,
// SDK version/capability/EULA inspection, and GNU Make guest module builds.

'use strict';
(() => {

const Wasi = typeof importScripts === 'function'
  ? (importScripts('./wasi.js'), globalThis.WasiRuntime)
  : require('./wasi.js');
const {
  dec, MemVFS, WasiKernel, assetCache, loadSystemConfig, populateSystemVfs,
  prefetchSysrootFiles, loadStoreModule, probeWasmRuntimeMs,
} = Wasi;

class ArchiveFormatError extends Error {
  constructor(kind, title, detail) { super(title); this.kind = kind; this.title = title; this.detail = detail; }
}

// ---------------------------------------------------------------------------
// Selective FMOD HTML5 SDK .zip Extraction & Metadata Detection
// ---------------------------------------------------------------------------

function matchSdkApiSubpath(entryPath) {
  const clean = entryPath.replace(/\\/g, '/').replace(/^\/+/, '');
  const idx = clean.indexOf('api/');
  if (idx === -1 || (idx > 0 && clean[idx - 1] !== '/')) return null;
  const rel = clean.slice(idx);
  if (rel.endsWith('/') || !/^api\/(core|lowlevel|studio)\/(inc|lib)\//.test(rel)) return null;
  if (/\/lib\/(asm\.js|wasm|js|browser)\//.test(rel)) return null;
  if (/(?:_js|_bindings|L_wasm|_reduced_wasm|L|_reduced)\.(?:a|bc)$/i.test(rel)) return null;
  return /\.(dll|lib|js|mem|d\.ts|wasm)$/i.test(rel) ? null : rel;
}

function matchSdkDocLicense(entryPath) {
  const clean = entryPath.replace(/\\/g, '/').replace(/^\/+/, '');
  return /(?:^|\/)doc\/license\.txt$/i.test(clean) || /^license\.txt$/i.test(clean) ? 'doc/LICENSE.TXT' : null;
}

async function sliceBytes(src, start, end) {
  if (src instanceof Uint8Array) return src.subarray(start, end);
  if (src instanceof ArrayBuffer) return new Uint8Array(src, start, end - start);
  return new Uint8Array(await src.slice(start, end).arrayBuffer());
}

async function extractSdkArchive(src, fileName, vfs, { includeLicense = false } = {}) {
  const label = fileName || 'selected file';
  if (fileName && !/\.zip$/i.test(fileName)) {
    throw new ArchiveFormatError('error', `Unsupported file format: ${label}`, 'Expected fmodstudioapi*html5.zip');
  }
  const total = src instanceof Uint8Array || src instanceof ArrayBuffer ? src.byteLength : src.size;
  if (total < 4) throw new ArchiveFormatError('warn', `Invalid ZIP archive: ${label}`, 'File is empty or truncated');
  const head = await sliceBytes(src, 0, 4);
  if (head[0] !== 0x50 || head[1] !== 0x4b || (head[2] !== 3 && head[2] !== 5 && head[2] !== 7)) {
    throw new ArchiveFormatError('warn', `Invalid ZIP archive: ${label}`, 'Missing PKZIP header signature');
  }
  if (head[2] === 5 && head[3] === 6) return 0;

  try {
    const tailLen = Math.min(total, 65558);
    const tail = await sliceBytes(src, total - tailLen, total);
    const tdv = new DataView(tail.buffer, tail.byteOffset, tail.byteLength);
    let eocd = -1;
    for (let i = tail.byteLength - 22; i >= 0; i--) {
      if (tdv.getUint32(i, true) === 0x06054b50) { eocd = i; break; }
    }
    if (eocd === -1) throw new Error('End-of-Central-Directory signature not found');

    const cdSize = tdv.getUint32(eocd + 12, true), cdOff = tdv.getUint32(eocd + 16, true);
    const cd = await sliceBytes(src, cdOff, cdOff + cdSize);
    const cdv = new DataView(cd.buffer, cd.byteOffset, cd.byteLength);

    let p = 0, count = 0;
    while (p + 46 <= cd.byteLength && cdv.getUint32(p, true) === 0x02014b50) {
      const method = cdv.getUint16(p + 10, true);
      const compSz = cdv.getUint32(p + 20, true), uncompSz = cdv.getUint32(p + 24, true);
      const nLen = cdv.getUint16(p + 28, true), xLen = cdv.getUint16(p + 30, true), cLen = cdv.getUint16(p + 32, true);
      const lOff = cdv.getUint32(p + 42, true);
      const name = dec.decode(cd.subarray(p + 46, p + 46 + nLen));
      p += 46 + nLen + xLen + cLen;
      if (name.endsWith('/') || name.endsWith('\\')) continue;

      const apiRel = matchSdkApiSubpath(name);
      const dstRel = apiRel || (includeLicense ? matchSdkDocLicense(name) : null);
      if (!dstRel) continue;

      const lhdr = await sliceBytes(src, lOff, lOff + 30);
      const ldv = new DataView(lhdr.buffer, lhdr.byteOffset, lhdr.byteLength);
      if (ldv.getUint32(0, true) !== 0x04034b50) throw new Error(`Corrupt local header for ${name}`);
      const start = lOff + 30 + ldv.getUint16(26, true) + ldv.getUint16(28, true);
      const raw = await sliceBytes(src, start, start + compSz);

      let bytes;
      if (method === 0) bytes = new Uint8Array(raw);
      else if (method === 8) {
        const stream = new Blob([raw]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
        bytes = new Uint8Array(await new Response(stream).arrayBuffer());
        if (bytes.byteLength === 0 && uncompSz > 0) throw new Error(`Truncated deflate stream in ${name}`);
      } else throw new Error(`Unsupported ZIP compression method ${method} for ${name}`);

      vfs.writeFile(`/sdk/${dstRel}`, bytes, true, 1700000001500000000n);
      if (apiRel) count++;
    }
    return count;
  } catch (err) {
    throw new ArchiveFormatError('warn', `Invalid ZIP archive: ${label}`, err?.message || 'Corrupt ZIP structure');
  }
}

function detectSdkMetadata(vfs, fileName = '', { requireLicense = false } = {}) {
  const hdr =
    vfs.readFileText('/sdk/api/core/inc/fmod_common.h') ||
    vfs.readFileText('/sdk/api/lowlevel/inc/fmod_common.h') ||
    vfs.readFileText('/sdk/api/core/inc/fmod.h') ||
    vfs.readFileText('/sdk/api/lowlevel/inc/fmod.h') || '';

  let ver = null, verHex = null, verStr = null;
  const m = hdr.match(/#\s*define\s+FMOD_VERSION\s+(0x[0-9a-fA-F]+)/);
  if (m) {
    const val = parseInt(m[1], 16) >>> 0;
    verHex = '0x' + val.toString(16).padStart(8, '0');
    const p = ((val >>> 16) & 0xffff).toString(16);
    const maj = ((val >>> 8) & 0xff).toString(16).padStart(2, '0');
    const min = (val & 0xff).toString(16).padStart(2, '0');
    verStr = `${p}.${maj}.${min}`;
    if (!['110', '202', '203', '204'].includes(p + maj)) {
      throw new ArchiveFormatError('warn', `Unsupported FMOD ${verStr} SDK`, 'Supports FMOD 1.10, 2.02, 2.03, or 2.04');
    }
    ver = p + maj;
  }
  if (!ver) ver = ['204', '203', '202', '110'].find((c) => fileName.includes(c)) || null;
  if (!ver) throw new ArchiveFormatError('warn', `Unrecognized FMOD SDK version in ${fileName || 'archive'}`, 'Expected FMOD 1.10, 2.02, 2.03, or 2.04 headers');

  const hasAll = (...ps) => ps.every((p) => Boolean(vfs.resolve(p)));
  const supportsThreads =
    (ver === '203' && hasAll('/sdk/api/core/lib/w32/fmodP_wasm.a', '/sdk/api/studio/lib/w32/fmodstudioP_wasm.a')) ||
    (ver === '204' && hasAll('/sdk/api/core/lib/node/pthreads/c_cpp/fmodNP.a', '/sdk/api/studio/lib/node/pthreads/c_cpp/fmodstudioNP.a'));
  const supportsSingleThread =
    (ver === '203' && hasAll('/sdk/api/core/lib/w32/fmod_wasm.a', '/sdk/api/studio/lib/w32/fmodstudio_wasm.a')) ||
    (ver === '204' && hasAll('/sdk/api/core/lib/node/single_threaded/c_cpp/fmodN.a', '/sdk/api/studio/lib/node/single_threaded/c_cpp/fmodstudioN.a'));
  const supportsSimd =
    (ver === '110' && hasAll('/sdk/api/studio/lib/bitcode/fmodstudio.bc')) ||
    (ver === '202' && hasAll('/sdk/api/studio/lib/fastcomp/bitcode/fmodstudio.bc'));

  const resolvedVerStr = verStr || `${ver[0]}.${ver.slice(1)}`;
  if ((ver === '110' || ver === '202') && !supportsSimd) {
    throw new ArchiveFormatError('warn', `Unsupported FMOD ${resolvedVerStr} archive (not HTML5 SDK)`, 'Missing HTML5 fmodstudio.bc bitcode library');
  }
  if ((ver === '203' || ver === '204') && !supportsThreads && !supportsSingleThread) {
    throw new ArchiveFormatError('warn', `Unsupported FMOD ${resolvedVerStr} archive (not HTML5 SDK)`, 'Missing HTML5 Wasm static libraries (.a)');
  }

  const eulaText = (vfs.readFileText('/sdk/doc/LICENSE.TXT') || '').replace(/^\uFEFF/, '').replace(/\r\n?/g, '\n').trim();
  if (requireLicense && !eulaText) {
    throw new ArchiveFormatError('warn', `Incomplete FMOD ${resolvedVerStr} archive`, 'Missing doc/LICENSE.TXT (FMOD End User Licence Agreement)');
  }
  return { ver, verHex: verHex || `0x000${ver}00`, verStr: resolvedVerStr, supportsThreads, supportsSingleThread, supportsSimd, eulaText };
}

async function inspectSdkArchive(fileOrBuf, fileName = '') {
  const vfs = new MemVFS();
  vfs.mkdirp('/sdk');
  try {
    const extractedFiles = await extractSdkArchive(fileOrBuf, fileName, vfs, { includeLicense: true });
    if (!extractedFiles) return { status: 'warn', title: `No FMOD HTML5 SDK files found in ${fileName || 'archive'}`, detail: 'Expected api/*/{inc,lib}/*' };
    return { status: 'ok', ...detectSdkMetadata(vfs, fileName, { requireLicense: true }), extractedFiles };
  } catch (err) {
    return err instanceof ArchiveFormatError
      ? { status: err.kind, title: err.title, detail: err.detail }
      : { status: 'warn', title: `Could not read ${fileName || 'archive'}`, detail: err?.message || String(err) };
  }
}

// ---------------------------------------------------------------------------
// Guest Module Build Pipeline (delegated to bundled guest/Makefile + GNU Make)
// ---------------------------------------------------------------------------

function parseExtraFlags(raw) {
  const s = String(raw || '').trim();
  if (!s) return [];
  const out = [];
  let cur = '', active = false, q = '';
  for (let i = 0; i < s.length; i++) {
    const c = s[i];
    if (q) {
      if (c === q) q = '';
      else if (c === '\\' && q === '"' && i + 1 < s.length) cur += s[++i];
      else cur += c;
    } else if (c === "'" || c === '"') { q = c; active = true; }
    else if (c === '\\' && i + 1 < s.length) { cur += s[++i]; active = true; }
    else if (/\s/.test(c)) { if (active) { out.push(cur); cur = ''; active = false; } }
    else { cur += c; active = true; }
  }
  if (q) throw new Error(`Unclosed ${q} quote in Additional Flags`);
  if (active) out.push(cur);
  for (const tok of out) {
    if (tok === '-o' || tok.startsWith('-o=')) throw new Error('"-o" in Additional Flags is managed by Output Filename');
    if (!tok.startsWith('-')) throw new Error(`Invalid wamrc argument "${tok}" (expected '--option=value')`);
  }
  return out;
}

async function buildGuestModule(options, emit) {
  const t0 = performance.now();
  const {
    sdkArchive, sdkFileName = 'fmodstudioapi_html5.zip', ver: verOpt = '',
    threads: threadsOpt = null, simd: simdOpt = null, aot = false,
    aotTarget = 'aarch64', aotCpu = '', aotCpuFeatures = '', aotExtraFlags = '',
    aotOptLevel = 3, aotDisableLto = false, maxMemory = 134217728, stripDebug = true, outputStem = '',
  } = options;

  if (!sdkArchive) throw new Error('No FMOD HTML5 SDK archive provided');
  if (maxMemory <= 0 || maxMemory % 65536 !== 0) throw new Error(`MAX_MEMORY (${maxMemory}) must be a multiple of 64 KiB`);
  const extraAotFlags = aot ? parseExtraFlags(aotExtraFlags) : [];

  const scale = aot ? 0.62 : 1.0;
  const prog = (basePct, detail) => emit({ type: 'progress', pct: Math.min(99, basePct * scale), detail });
  const stat = (phase, message) => emit({ type: 'status', phase, message });
  const log = (tool) => (line) => emit({ type: 'log', tool, line });
  const srcOf = (argv) => (argv.find((a) => /\.(c|cpp|bc)$/.test(a)) || '').split('/').pop();

  stat('extract', `Extracting ${sdkFileName}...`);
  prog(4, `Reading ${sdkFileName}`);
  const vfs = new MemVFS();
  vfs.mkdirp('/sdk');
  const extractedFiles = await extractSdkArchive(sdkArchive, sdkFileName, vfs);
  if (!extractedFiles) throw new Error(`No api/*/{inc,lib}/* files found in ${sdkFileName}`);

  const detected = detectSdkMetadata(vfs, sdkFileName);
  const ver = verOpt || detected.ver;
  const threads = threadsOpt !== null ? Boolean(threadsOpt) : (ver === '203' || ver === '204') && detected.supportsThreads;
  const simd = simdOpt !== null ? Boolean(simdOpt) : ver === '110' || ver === '202';

  if (threads && !['203', '204'].includes(ver)) throw new Error(`THREADS=1 requires FMOD 2.03 or 2.04 (got ${ver})`);
  if (threads && !detected.supportsThreads) throw new Error(`FMOD ${detected.verStr} archive lacks multi-threaded libraries`);
  if (simd && ['203', '204'].includes(ver)) throw new Error(`SIMD=1 requires bitcode SDK (FMOD 1.10 or 2.02; got ${ver})`);

  const flavor = `${ver}${threads ? 't' : ''}${simd ? 's' : ''}`;
  const moduleName = outputStem || `fmod${flavor}.faux`;
  emit({ type: 'detected', ver, verHex: detected.verHex, verStr: detected.verStr, flavor, moduleName, extractedFiles });

  const sys = await loadSystemConfig();
  stat('toolchain', 'Loading WASI sysroot & toolchain...');
  await prefetchSysrootFiles(sys, { threads }, (done, total, bytes) => {
    prog(6 + 10 * (done / total), `Prefetched ${done}/${total} sysroot files (${(bytes / 1048576).toFixed(1)} MiB)`);
  });

  const keys = Object.entries(sys.store || {}).filter(([k, s]) => Boolean(s.preload || (aot && k === 'wamrc'))).map(([k]) => k);
  for (let i = 0; i < keys.length; i++) {
    prog(16 + 12 * (i / keys.length), `Compiling ${keys[i]}.wasm (${i + 1}/${keys.length})`);
    await loadStoreModule(keys[i], emit, 'tailor');
  }

  populateSystemVfs(vfs, sys, 1700000000000000000n);
  vfs.writeFile('/work/sdk.zip', new Uint8Array(0), true, 1700000001000000000n);
  vfs.writeFile('/sdk/.extracted', '', false, 1700000002000000000n);

  const wasmOutPath = `/work/build/${moduleName}.wasm`, aotOutPath = `/work/build/${moduleName}.aot`;
  const timings = {};
  let compileStep = 0, wasmReadyCopy = null;

  const kernel = new WasiKernel(vfs, {
    defaultEnv: sys.environment || {},
    storeModules: assetCache.modules,
    onStdout: log('make'),
    onStderr: log('make'),
    onSpawnStart(tool, argv) {
      if (tool === 'clang' || tool === 'clang++') {
        if (argv.includes('-c')) {
          const src = srcOf(argv), isBc = src.endsWith('.bc');
          stat(isBc ? 'bitcode' : 'compile', `Compiling ${src || 'object'}...`);
          prog(isBc ? 56 : Math.min(52, 30 + compileStep * 8), `${tool} -c ${src}`);
        } else {
          stat('link', `Linking ${moduleName}.wasm...`);
          prog(86, 'Linking reactor module via wasm-ld');
        }
        return { onStdout: log('clang'), onStderr: log('clang') };
      }
      if (tool === 'wasm-ld' || tool === 'lld' || tool === 'llvm-nm') return { onStdout: log(tool), onStderr: log(tool) };
      if (tool === 'wamrc') {
        const wView = vfs.readFileBytes(wasmOutPath);
        if (wView && !wasmReadyCopy) {
          wasmReadyCopy = wView.slice();
          emit({ type: 'wasm-ready', moduleName, wasmBytes: wasmReadyCopy.slice() });
          vfs.removeTree('/sdk');
          vfs.removeTree(`/work/build/${flavor}`);
        }
        stat('aot', `Compiling ${moduleName}.aot (${aotTarget} -O${aotOptLevel})...`);
        emit({ type: 'progress', pct: 64, detail: 'Initializing wamrc AOT compiler...' });
        return {
          onStderr: log('wamrc'),
          onStdout(line) {
            emit({ type: 'log', tool: 'wamrc', line });
            const m = line.match(/Compiled\s+(\d+)\/(\d+)\s+functions/i);
            if (m) emit({ type: 'progress', pct: 66 + 18 * (Number(m[1]) / Number(m[2])), detail: `IR codegen: ${m[1]} / ${m[2]} functions` });
            else if (line.includes('Running llvm optimization passes')) emit({ type: 'progress', pct: 86, detail: 'Running LLVM optimization passes...' });
            else if (line.includes('Emitting object file')) emit({ type: 'progress', pct: 93, detail: `Emitting ${aotTarget} machine code...` });
            else if (line.includes('Emitting AOT file')) emit({ type: 'progress', pct: 97, detail: `Finalizing ${moduleName}.aot...` });
          },
        };
      }
      return null;
    },
    onSpawnDone(tool, argv, code, ms, mem) {
      if (code !== 0) return;
      const mb = (mem / 1048576).toFixed(1);
      if (tool === 'clang' || tool === 'clang++') {
        if (argv.includes('-c')) {
          const src = srcOf(argv);
          if (src.endsWith('.bc')) timings.bitcodeMs = ms;
          else { compileStep++; timings.shimsMs = (timings.shimsMs || 0) + ms; }
          emit({ type: 'log', tool: 'tailor', line: `compiled ${src} in ${ms}ms (${mb} MiB)` });
        } else {
          timings.linkMs = ms;
          emit({ type: 'log', tool: 'tailor', line: `linked ${moduleName}.wasm in ${ms}ms (${mb} MiB)` });
        }
      } else if (tool === 'wamrc') {
        timings.aotMs = ms;
        emit({ type: 'log', tool: 'tailor', line: `compiled ${moduleName}.aot in ${ms}ms (${mb} MiB)` });
      }
    },
  });

  const makeArgs = [
    '/run/current-system/sw/bin/make', '-C', sys.guestDir,
    'SDK_ARCHIVE=/work/sdk.zip', 'SDKDIR=/sdk', 'OUT=/work/build',
    `VER=${ver}`, `THREADS=${threads ? 1 : 0}`, `SIMD=${simd ? 1 : 0}`, `AOT=${aot ? 1 : 0}`,
    `MAX_MEMORY=${maxMemory}`,
    `EXPORTS=/work/build/${moduleName}.exports`, `WASM_OUT=${wasmOutPath}`, `AOT_OUT=${aotOutPath}`,
    ...(ver === '110' || ver === '202' ? ['OPT=-O3'] : []),
    ...(stripDebug ? ['LDLIBS=-Wl,--strip-debug -lc++abi -lc++ -lc'] : []),
  ];
  if (aot) {
    makeArgs.push(`WAMRC_FLAGS=${[
      `--target=${aotTarget}`, `--opt-level=${aotOptLevel}`,
      '--size-level=0', '--bounds-checks=1', '--stack-bounds-checks=1', '-v=3',
      ...(aotCpu ? [`--cpu=${aotCpu}`] : []),
      ...(aotCpuFeatures ? [`--cpu-features=${aotCpuFeatures}`] : []),
      ...(aotDisableLto ? ['--disable-llvm-lto'] : []),
      ...(!simd ? ['--disable-simd'] : []),
      ...(threads ? ['--enable-multi-thread'] : []),
      ...extraAotFlags,
    ].join(' ')}`);
  }

  const rc = kernel.execSync(makeArgs[0], makeArgs, {}, '/work');
  if (rc !== 0) throw new Error(`make failed building ${moduleName} (exit code ${rc})`);

  const wasmBytes = wasmReadyCopy || vfs.readFileBytes(wasmOutPath)?.slice();
  if (!wasmBytes) throw new Error(`Expected output ${wasmOutPath} not found`);
  const aotBytes = aot ? vfs.readFileBytes(aotOutPath)?.slice() : null;
  if (aot && !aotBytes) throw new Error(`Expected output ${aotOutPath} not found`);

  timings.totalMs = Math.round(performance.now() - t0);
  return {
    ver, verHex: detected.verHex, verStr: detected.verStr, flavor, moduleName,
    threads, simd, wasmBytes, aotBytes, peakMemBytes: kernel.peakMemBytes, timings,
  };
}

if (typeof self !== 'undefined' && typeof self.postMessage === 'function') {
  self.onmessage = async (ev) => {
    const msg = ev.data || {};
    const emit = (p) => (p?.type === 'wasm-ready' && p.wasmBytes ? self.postMessage(p, [p.wasmBytes.buffer]) : self.postMessage(p));
    try {
      if (msg.baseUrl) assetCache.baseUrl = msg.baseUrl;
      if (msg.type === 'probe-runtime') {
        emit({ type: 'runtime-probed', probeMs: await probeWasmRuntimeMs(msg.iters || 15000000) });
      } else if (msg.type === 'inspect') {
        emit({ type: 'inspect-result', inspectId: msg.inspectId || 0, ...(await inspectSdkArchive(msg.sdkArchive, msg.sdkFileName || '')) });
      } else if (msg.type === 'build') {
        const result = await buildGuestModule(msg.options, emit);
        self.postMessage({ type: 'done', result }, [result.wasmBytes.buffer, ...(result.aotBytes ? [result.aotBytes.buffer] : [])]);
      }
    } catch (err) {
      emit({ type: 'error', message: err?.message || String(err) });
    }
  };
}

if (typeof module !== 'undefined' && module.exports) {
  module.exports = {
    ...Wasi, ArchiveFormatError,
    extractSdkArchive, detectSdkMetadata, inspectSdkArchive, buildGuestModule, parseExtraFlags,
  };
}
})();
