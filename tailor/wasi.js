// SPDX-License-Identifier: Zlib
// In-browser and Node.js WASI Preview 1 virtual filesystem, env.wasi_spawn
// process kernel with POSIX `sh -c` runner, and lazy /nix/store loader.

'use strict';
(() => {

const WASI_ESUCCESS = 0, WASI_EBADF = 8, WASI_EEXIST = 20, WASI_EINVAL = 28;
const WASI_EISDIR = 31, WASI_ELOOP = 32, WASI_ENOENT = 44, WASI_ENOSYS = 52;
const WASI_ENOTDIR = 54, WASI_ENOTEMPTY = 55, WASI_ENOTSUP = 58;

const WASI_FT_CHAR = 2, WASI_FT_DIR = 3, WASI_FT_FILE = 4, WASI_FT_SYMLINK = 7;
const WASI_LOOKUP_SYMLINK_FOLLOW = 1, WASI_FDFLAG_APPEND = 1;
const WASI_O_CREAT = 1, WASI_O_DIRECTORY = 2, WASI_O_EXCL = 4, WASI_O_TRUNC = 8;
const SPAWN_OUT_APPEND = 1, SPAWN_ERR_APPEND = 2, SPAWN_ERR_TO_OUT = 4;
const WASI_RIGHTS_ALL = 0x1fffffffffffffffn;

const enc = new TextEncoder();
const dec = new TextDecoder('utf-8', { fatal: false });

// 72-byte WebAssembly 1.0 integer loop probe: run(n: i32) -> i32
const JIT_PROBE_WASM = new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 6, 1, 96, 1, 127, 1, 127, 3, 2, 1, 0, 7, 7, 1,
  3, 114, 117, 110, 0, 0, 10, 41, 1, 39, 1, 1, 127, 2, 64, 3, 64, 32, 0, 69, 13,
  1, 32, 1, 32, 0, 106, 32, 1, 65, 1, 118, 115, 33, 1, 32, 0, 65, 1, 107, 33, 0,
  12, 0, 11, 11, 32, 1, 11,
]);

async function probeWasmRuntimeMs(iters = 15000000) {
  const { instance } = await WebAssembly.instantiate(JIT_PROBE_WASM);
  for (let i = 0; i < 200; i++) instance.exports.run(2000);
  const t0 = performance.now();
  instance.exports.run(iters);
  return performance.now() - t0;
}

class WasiExitError extends Error {
  constructor(code) { super(`WASI proc_exit(${code})`); this.code = code >>> 0; }
}

// ---------------------------------------------------------------------------
// Symlink-capable In-Memory Virtual File System (with lazy HTTP store nodes)
// ---------------------------------------------------------------------------

let nextVfsIno = 1n;

class MemVFS {
  constructor() {
    this._clockNs = 1700000010000000000n;
    this.root = this._makeDir(1700000000000000000n);
  }
  nowNs() {
    const wall = BigInt(Date.now()) * 1000000n;
    return (this._clockNs = wall > this._clockNs ? wall : this._clockNs + 1000n);
  }
  _makeDir(mtimeNs = null) { return { kind: 'dir', ino: nextVfsIno++, entries: new Map(), mtimeNs: mtimeNs ?? this.nowNs() }; }
  _makeSymlink(target, mtimeNs = null) { return { kind: 'symlink', ino: nextVfsIno++, target: String(target), mtimeNs: mtimeNs ?? this.nowNs() }; }
  _makeFile(bytes, immutable = false, mtimeNs = null) {
    const u8 = bytes === null ? null : (bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes));
    return { kind: 'file', ino: nextVfsIno++, buf: u8, len: u8 ? u8.byteLength : 0, immutable, remotePath: null, fetcher: null, mtimeNs: mtimeNs ?? this.nowNs() };
  }

  static normalizePath(rawPath, baseDir = '/') {
    const stack = [];
    for (const part of (rawPath.startsWith('/') ? rawPath : `${baseDir}/${rawPath}`).split('/')) {
      if (!part || part === '.') continue;
      if (part === '..') stack.pop(); else stack.push(part);
    }
    return stack;
  }

  resolveWithPath(pathStr, baseDir = '/', followLast = true, maxLinks = 32) {
    const raw = pathStr.startsWith('/') ? pathStr : `${baseDir}/${pathStr}`;
    const queue = raw.split('/').filter(Boolean);
    let cur = this.root, linksLeft = maxLinks;
    const stack = [{ name: '', node: this.root }];

    while (queue.length > 0) {
      const part = queue.shift();
      if (!part || part === '.') continue;
      if (part === '..') {
        if (stack.length > 1) { stack.pop(); cur = stack[stack.length - 1].node; }
        continue;
      }
      if (cur.kind !== 'dir') return null;
      const child = cur.entries.get(part);
      if (!child) return null;

      if (child.kind === 'symlink' && (queue.length > 0 || followLast)) {
        if (--linksLeft < 0) return null;
        if (child.target.startsWith('/')) { cur = this.root; stack.length = 1; }
        const tparts = child.target.split('/').filter(Boolean);
        for (let i = tparts.length - 1; i >= 0; i--) queue.unshift(tparts[i]);
        continue;
      }
      cur = child;
      stack.push({ name: part, node: child });
    }
    return {
      node: cur,
      path: stack.length <= 1 ? '/' : '/' + stack.slice(1).map((e) => e.name).join('/'),
    };
  }

  resolve(pathStr, baseDir = '/', followLast = true) {
    return this.resolveWithPath(pathStr, baseDir, followLast)?.node || null;
  }

  mkdirp(pathStr, mtimeNs = null) {
    let cur = this.root;
    for (const part of MemVFS.normalizePath(pathStr)) {
      let next = cur.entries.get(part);
      if (next?.kind === 'symlink') next = this.resolve(next.target, '/', true);
      if (!next) cur.entries.set(part, (next = this._makeDir(mtimeNs)));
      else if (next.kind !== 'dir') throw new Error(`Not a directory: ${part} in ${pathStr}`);
      cur = next;
    }
    return cur;
  }

  resolveParent(pathStr, baseDir = '/', createParents = false) {
    const cleaned = pathStr.replace(/\/+$/, '');
    const combined = cleaned.startsWith('/') ? cleaned : `${baseDir}/${cleaned}`;
    const slash = combined.lastIndexOf('/');
    const parentStr = slash <= 0 ? '/' : combined.slice(0, slash);
    const name = combined.slice(slash + 1);
    if (!name || name === '.' || name === '..') return { parent: null, name: '' };
    const parent = this.resolve(parentStr, '/', true);
    if (!parent || parent.kind !== 'dir') {
      return createParents ? { parent: this.mkdirp(parentStr), name } : { parent: null, name: '' };
    }
    return { parent, name };
  }

  _putNode(pathStr, node, mtimeNs = null) {
    const parts = MemVFS.normalizePath(pathStr);
    if (!parts.length) throw new Error('Cannot overwrite root directory');
    const name = parts.pop();
    this.mkdirp('/' + parts.join('/'), mtimeNs).entries.set(name, node);
    return node;
  }

  writeFile(pathStr, data, immutable = false, mtimeNs = null) {
    const bytes = typeof data === 'string' ? enc.encode(data) : data;
    return this._putNode(pathStr, this._makeFile(bytes, immutable, mtimeNs), mtimeNs);
  }

  writeLazyFile(pathStr, byteLength, remotePath, fetcher, mtimeNs = null) {
    const node = this._makeFile(null, true, mtimeNs);
    node.len = byteLength >>> 0; node.remotePath = String(remotePath); node.fetcher = fetcher;
    return this._putNode(pathStr, node, mtimeNs);
  }
  symlink(pathStr, target, mtimeNs = null) { return this._putNode(pathStr, this._makeSymlink(target, mtimeNs), mtimeNs); }
  readlink(pathStr, baseDir = '/') { const n = this.resolve(pathStr, baseDir, false); return n?.kind === 'symlink' ? n.target : null; }

  static materializeNode(node) {
    if (!node || node.kind !== 'file' || node.buf !== null) return;
    const fetched = node.fetcher(node.remotePath);
    node.buf = fetched instanceof Uint8Array ? fetched : new Uint8Array(fetched);
    node.len = node.buf.byteLength; node.fetcher = null;
  }

  readFileBytes(pathStr) {
    const node = this.resolve(pathStr, '/', true);
    if (!node || node.kind !== 'file') return null;
    MemVFS.materializeNode(node);
    return node.buf.subarray(0, node.len);
  }
  readFileText(pathStr) { const b = this.readFileBytes(pathStr); return b ? dec.decode(b) : null; }
  removeTree(pathStr) { const { parent, name } = this.resolveParent(pathStr); if (parent && name) parent.entries.delete(name); }

  static ensureWritableCapacity(node, requiredLen) {
    MemVFS.materializeNode(node);
    if (node.immutable) {
      const next = new Uint8Array(Math.max(requiredLen, node.len, 64));
      next.set(node.buf.subarray(0, node.len));
      node.buf = next; node.immutable = false; node.remotePath = null; node.fetcher = null;
      return;
    }
    if (requiredLen <= node.buf.byteLength) return;
    let cap = Math.max(node.buf.byteLength * 2, 256);
    while (cap < requiredLen) cap *= 2;
    const next = new Uint8Array(cap);
    next.set(node.buf.subarray(0, node.len));
    node.buf = next;
  }
}

// ---------------------------------------------------------------------------
// WASI Preview 1 Syscall Layer + env.wasi_spawn
// ---------------------------------------------------------------------------

class WasiPreview1 {
  constructor(vfs, {
    args = [], env = {}, cwd = '/work', onStdout = null, onStderr = null,
    kernel = null, inheritFds = null, stdinPath = null, stdoutPath = null, stderrPath = null, spawnFlags = 0,
  } = {}) {
    this.vfs = vfs;
    this.args = args;
    this.envObj = { ...env };
    this.envList = Object.entries(this.envObj).map(([k, v]) => `${k}=${v}`);
    this.cwd = cwd || '/work';
    this.onStdout = onStdout;
    this.onStderr = onStderr;
    this.kernel = kernel;
    this.memory = this._buf = this._dv = this._u8 = null;
    this.outLine = ['', ''];

    const openOut = (p, append) => {
      let node = vfs.resolve(p, this.cwd, true);
      if (node?.kind === 'file') {
        if (!append) {
          node.buf = new Uint8Array(64); node.len = 0; node.immutable = false;
          node.remotePath = null; node.fetcher = null;
        } else {
          MemVFS.materializeNode(node);
        }
        node.mtimeNs = vfs.nowNs();
      } else {
        node = vfs.writeFile(p.startsWith('/') ? p : `${this.cwd}/${p}`, new Uint8Array(64), false);
        node.len = 0;
      }
      return { kind: 'file', node, pos: append ? node.len : 0, flags: append ? WASI_FDFLAG_APPEND : 0 };
    };

    const inNode = stdinPath ? vfs.resolve(stdinPath, this.cwd, true) : null;
    const fd0 = inNode?.kind === 'file' ? { kind: 'file', node: inNode, pos: 0, flags: 0 } : inheritFds?.[0] || { kind: 'stdio', stream: 0, flags: 0 };
    const fd1 = stdoutPath ? openOut(stdoutPath, (spawnFlags & SPAWN_OUT_APPEND) !== 0) : inheritFds?.[1] || { kind: 'stdio', stream: 1, flags: 0 };
    const fd2 = (spawnFlags & SPAWN_ERR_TO_OUT) ? fd1 : stderrPath ? openOut(stderrPath, (spawnFlags & SPAWN_ERR_APPEND) !== 0) : inheritFds?.[2] || { kind: 'stdio', stream: 2, flags: 0 };
    this.fds = new Map([[0, fd0], [1, fd1], [2, fd2], [3, { kind: 'dir', node: vfs.root, path: '/', preopenName: '/', flags: 0 }]]);
    vfs.mkdirp(this.cwd);
    this.nextFd = 4;
  }

  _mem() {
    if (this.memory.buffer !== this._buf) {
      this._buf = this.memory.buffer;
      this._dv = new DataView(this._buf);
      this._u8 = new Uint8Array(this._buf);
    }
  }
  _view() { this._mem(); return this._dv; }
  _bytes() { this._mem(); return this._u8; }
  _str(ptr, len) { return dec.decode(this._bytes().subarray(ptr >>> 0, (ptr + len) >>> 0)); }

  _cstr(ptr) {
    if (!ptr) return null;
    const u8 = this._bytes();
    let end = ptr >>> 0;
    while (end < u8.byteLength && u8[end] !== 0) end++;
    return dec.decode(u8.subarray(ptr >>> 0, end));
  }

  _cstrVec(ptr) {
    if (!ptr) return null;
    const dv = this._view(), out = [];
    for (let p = ptr >>> 0; p + 4 <= dv.byteLength; p += 4) {
      const s = dv.getUint32(p, true);
      if (!s) break;
      out.push(this._cstr(s));
    }
    return out;
  }

  static _ft(node) {
    return node.kind === 'dir' ? WASI_FT_DIR : node.kind === 'symlink' ? WASI_FT_SYMLINK : WASI_FT_FILE;
  }

  _emit(stream, text) {
    const slot = stream === 1 ? 0 : 1, cb = stream === 1 ? this.onStdout : this.onStderr;
    this.outLine[slot] += text;
    let nl;
    while ((nl = this.outLine[slot].indexOf('\n')) !== -1) {
      const line = this.outLine[slot].slice(0, nl).replace(/\r$/, '');
      this.outLine[slot] = this.outLine[slot].slice(nl + 1);
      cb?.(line);
    }
  }

  flushStreams() {
    for (const [slot, cb] of [[0, this.onStdout], [1, this.onStderr]]) {
      if (this.outLine[slot].length > 0) {
        cb?.(this.outLine[slot].replace(/\r$/, ''));
        this.outLine[slot] = '';
      }
    }
  }

  _stat(ptr, node) {
    const dv = this._view();
    this._bytes().fill(0, ptr, ptr + 64);
    dv.setBigUint64(ptr, 1n, true);
    dv.setBigUint64(ptr + 8, node.ino, true);
    dv.setUint8(ptr + 16, WasiPreview1._ft(node));
    dv.setBigUint64(ptr + 24, 1n, true);
    const sz = node.kind === 'file' ? BigInt(node.len) : node.kind === 'symlink' ? BigInt(enc.encode(node.target).byteLength) : 0n;
    dv.setBigUint64(ptr + 32, sz, true);
    const t = node.mtimeNs || 1700000000000000000n;
    dv.setBigUint64(ptr + 40, t, true);
    dv.setBigUint64(ptr + 48, t, true);
    dv.setBigUint64(ptr + 56, t, true);
  }

  _readAt(desc, iovsPtr, iovsLen, pos, advance, nreadPtr) {
    MemVFS.materializeNode(desc.node);
    const dv = this._view(), u8 = this._bytes();
    let total = 0;
    for (let i = 0; i < iovsLen; i++) {
      const p = dv.getUint32(iovsPtr + i * 8, true), l = dv.getUint32(iovsPtr + i * 8 + 4, true);
      if (!l) continue;
      const n = Math.min(l, Math.max(0, desc.node.len - pos));
      if (n > 0) { u8.set(desc.node.buf.subarray(pos, pos + n), p); pos += n; total += n; }
      if (n < l) break;
    }
    if (advance) desc.pos = pos;
    dv.setUint32(nreadPtr, total, true);
    return WASI_ESUCCESS;
  }

  _writeAt(desc, iovsPtr, iovsLen, pos, advance, nwrittenPtr) {
    const dv = this._view(), u8 = this._bytes();
    let total = 0;
    for (let i = 0; i < iovsLen; i++) {
      const p = dv.getUint32(iovsPtr + i * 8, true), l = dv.getUint32(iovsPtr + i * 8 + 4, true);
      if (!l) continue;
      if (advance && (desc.flags & WASI_FDFLAG_APPEND)) pos = desc.node.len;
      const end = pos + l;
      MemVFS.ensureWritableCapacity(desc.node, end);
      if (pos > desc.node.len) desc.node.buf.fill(0, desc.node.len, pos);
      desc.node.buf.set(u8.subarray(p, p + l), pos);
      pos = end;
      if (end > desc.node.len) desc.node.len = end;
      desc.node.mtimeNs = this.vfs.nowNs();
      total += l;
    }
    if (advance) desc.pos = pos;
    dv.setUint32(nwrittenPtr, total, true);
    return WASI_ESUCCESS;
  }

  createImports() {
    const self = this;
    const direntHdr = new Uint8Array(24), direntDv = new DataView(direntHdr.buffer);
    const dirOf = (fd) => { const d = self.fds.get(fd); return d?.kind === 'dir' ? d : null; };
    const parentIn = (dirFd, pPtr, pLen) => {
      const d = dirOf(dirFd);
      return d ? self.vfs.resolveParent(self._str(pPtr, pLen), d.path) : null;
    };
    const setTimes = (node, mtim, f) => {
      if (node) node.mtimeNs = (f & 8) ? self.vfs.nowNs() : (f & 4) ? mtim : node.mtimeNs;
    };
    const writeStrTable = (list, ptrs, buf) => {
      const dv = self._view(), u8 = self._bytes();
      let p = buf >>> 0;
      for (let i = 0; i < list.length; i++) {
        dv.setUint32(ptrs + i * 4, p, true);
        const b = enc.encode(list[i]);
        u8.set(b, p); u8[p + b.byteLength] = 0; p += b.byteLength + 1;
      }
      return WASI_ESUCCESS;
    };
    const sizeStrTable = (list, countPtr, sizePtr) => {
      const dv = self._view();
      let total = 0;
      for (const s of list) total += enc.encode(s).byteLength + 1;
      dv.setUint32(countPtr, list.length, true);
      dv.setUint32(sizePtr, total, true);
      return WASI_ESUCCESS;
    };

    const base = {
      args_sizes_get: (c, s) => sizeStrTable(self.args, c, s),
      args_get: (p, b) => writeStrTable(self.args, p, b),
      environ_sizes_get: (c, s) => sizeStrTable(self.envList, c, s),
      environ_get: (p, b) => writeStrTable(self.envList, p, b),
      clock_res_get(_id, resPtr) { self._view().setBigUint64(resPtr, 1000n, true); return WASI_ESUCCESS; },
      clock_time_get(id, _prec, ptr) {
        self._view().setBigUint64(ptr, id === 0 ? BigInt(Date.now()) * 1000000n : BigInt(Math.round(performance.now() * 1e6)), true);
        return WASI_ESUCCESS;
      },
      fd_prestat_get(fd, ptr) {
        const d = self.fds.get(fd);
        if (!d?.preopenName) return WASI_EBADF;
        self._view().setUint8(ptr, 0);
        self._view().setUint32(ptr + 4, enc.encode(d.preopenName).byteLength, true);
        return WASI_ESUCCESS;
      },
      fd_prestat_dir_name(fd, ptr, len) {
        const d = self.fds.get(fd);
        if (!d?.preopenName) return WASI_EBADF;
        self._bytes().set(enc.encode(d.preopenName).subarray(0, len), ptr);
        return WASI_ESUCCESS;
      },
      fd_fdstat_get(fd, ptr) {
        const d = self.fds.get(fd);
        if (!d) return WASI_EBADF;
        const dv = self._view();
        self._bytes().fill(0, ptr, ptr + 24);
        dv.setUint8(ptr, d.kind === 'stdio' ? WASI_FT_CHAR : d.kind === 'dir' ? WASI_FT_DIR : WASI_FT_FILE);
        dv.setUint16(ptr + 2, d.flags || 0, true);
        dv.setBigUint64(ptr + 8, WASI_RIGHTS_ALL, true);
        dv.setBigUint64(ptr + 16, WASI_RIGHTS_ALL, true);
        return WASI_ESUCCESS;
      },
      fd_fdstat_set_flags(fd, flags) {
        const d = self.fds.get(fd);
        if (!d) return WASI_EBADF;
        d.flags = flags & 0xffff;
        return WASI_ESUCCESS;
      },
      fd_fdstat_set_rights: (fd) => (self.fds.has(fd) ? WASI_ESUCCESS : WASI_EBADF),
      fd_filestat_get(fd, ptr) {
        const d = self.fds.get(fd);
        if (!d) return WASI_EBADF;
        if (d.kind === 'stdio') { self._bytes().fill(0, ptr, ptr + 64); self._view().setUint8(ptr + 16, WASI_FT_CHAR); return WASI_ESUCCESS; }
        self._stat(ptr, d.node);
        return WASI_ESUCCESS;
      },
      fd_filestat_set_size(fd, sizeBig) {
        const d = self.fds.get(fd);
        if (d?.kind !== 'file') return WASI_EBADF;
        const sz = Number(sizeBig);
        MemVFS.ensureWritableCapacity(d.node, sz);
        if (sz > d.node.len) d.node.buf.fill(0, d.node.len, sz);
        d.node.len = sz;
        return WASI_ESUCCESS;
      },
      fd_filestat_set_times(fd, _atim, mtim, fstFlags) {
        const d = self.fds.get(fd);
        if (!d) return WASI_EBADF;
        setTimes(d.node, mtim, fstFlags);
        return WASI_ESUCCESS;
      },
      path_filestat_get(dirFd, flags, pPtr, pLen, bufPtr) {
        const dir = dirOf(dirFd);
        if (!dir) return WASI_EBADF;
        const node = self.vfs.resolve(self._str(pPtr, pLen), dir.path, (flags & WASI_LOOKUP_SYMLINK_FOLLOW) !== 0);
        if (!node) return WASI_ENOENT;
        self._stat(bufPtr, node);
        return WASI_ESUCCESS;
      },
      path_filestat_set_times(dirFd, flags, pPtr, pLen, _atim, mtim, fstFlags) {
        const dir = dirOf(dirFd);
        if (!dir) return WASI_EBADF;
        const node = self.vfs.resolve(self._str(pPtr, pLen), dir.path, (flags & WASI_LOOKUP_SYMLINK_FOLLOW) !== 0);
        if (!node) return WASI_ENOENT;
        setTimes(node, mtim, fstFlags);
        return WASI_ESUCCESS;
      },
      path_open(dirFd, dirFlags, pPtr, pLen, oflags, _rb, _ri, fdFlags, outPtr) {
        const dir = dirOf(dirFd);
        if (!dir) return WASI_EBADF;
        const raw = self._str(pPtr, pLen);
        const entry = self.vfs.resolveWithPath(raw, dir.path, (dirFlags & WASI_LOOKUP_SYMLINK_FOLLOW) !== 0);
        let node = entry?.node || null;
        if (node) {
          if ((oflags & WASI_O_CREAT) && (oflags & WASI_O_EXCL)) return WASI_EEXIST;
          if (node.kind === 'symlink') return WASI_ELOOP;
          if ((oflags & WASI_O_DIRECTORY) && node.kind !== 'dir') return WASI_ENOTDIR;
          if (node.kind === 'dir') {
            const fd = self.nextFd++;
            self.fds.set(fd, { kind: 'dir', node, path: entry.path || '/', flags: fdFlags & 0xffff });
            self._view().setUint32(outPtr, fd, true);
            return WASI_ESUCCESS;
          }
          if (oflags & WASI_O_TRUNC) {
            node.buf = new Uint8Array(64); node.len = 0; node.immutable = false;
            node.remotePath = null; node.fetcher = null; node.mtimeNs = self.vfs.nowNs();
          }
        } else {
          if (!(oflags & WASI_O_CREAT) || (oflags & WASI_O_DIRECTORY)) return WASI_ENOENT;
          const { parent, name } = self.vfs.resolveParent(raw, dir.path);
          if (!parent || !name) return WASI_ENOENT;
          node = self.vfs._makeFile(new Uint8Array(64), false);
          node.len = 0;
          parent.entries.set(name, node);
        }
        const fd = self.nextFd++;
        self.fds.set(fd, { kind: 'file', node, pos: 0, flags: fdFlags & 0xffff });
        self._view().setUint32(outPtr, fd, true);
        return WASI_ESUCCESS;
      },
      fd_read(fd, iovs, len, nread) {
        const d = self.fds.get(fd);
        if (!d) return WASI_EBADF;
        if (d.kind === 'stdio') { self._view().setUint32(nread, 0, true); return WASI_ESUCCESS; }
        return d.kind === 'file' ? self._readAt(d, iovs, len, d.pos, true, nread) : WASI_EISDIR;
      },
      fd_pread(fd, iovs, len, offBig, nread) {
        const d = self.fds.get(fd);
        if (!d) return WASI_EBADF;
        if (d.kind !== 'file') return WASI_EISDIR;
        const pos = Number(offBig);
        return pos < 0 ? WASI_EINVAL : self._readAt(d, iovs, len, pos, false, nread);
      },
      fd_write(fd, iovs, len, nwritten) {
        const d = self.fds.get(fd);
        if (!d) return WASI_EBADF;
        if (d.kind === 'stdio') {
          const dv = self._view(), u8 = self._bytes();
          let total = 0;
          for (let i = 0; i < len; i++) {
            const p = dv.getUint32(iovs + i * 8, true), l = dv.getUint32(iovs + i * 8 + 4, true);
            if (l > 0) { self._emit(d.stream, dec.decode(u8.subarray(p, p + l))); total += l; }
          }
          dv.setUint32(nwritten, total, true);
          return WASI_ESUCCESS;
        }
        return d.kind === 'file' ? self._writeAt(d, iovs, len, d.pos, true, nwritten) : WASI_EISDIR;
      },
      fd_pwrite(fd, iovs, len, offBig, nwritten) {
        const d = self.fds.get(fd);
        if (d?.kind !== 'file') return WASI_EBADF;
        const pos = Number(offBig);
        return pos < 0 ? WASI_EINVAL : self._writeAt(d, iovs, len, pos, false, nwritten);
      },
      fd_seek(fd, offBig, whence, outPtr) {
        const d = self.fds.get(fd);
        if (!d) return WASI_EBADF;
        if (d.kind !== 'file') return WASI_EINVAL;
        const delta = Number(offBig);
        const next = whence === 0 ? delta : whence === 1 ? d.pos + delta : whence === 2 ? d.node.len + delta : -1;
        if (next < 0) return WASI_EINVAL;
        d.pos = next;
        self._view().setBigUint64(outPtr, BigInt(next), true);
        return WASI_ESUCCESS;
      },
      fd_tell(fd, outPtr) {
        const d = self.fds.get(fd);
        if (d?.kind !== 'file') return WASI_EBADF;
        self._view().setBigUint64(outPtr, BigInt(d.pos), true);
        return WASI_ESUCCESS;
      },
      fd_close: (fd) => (fd <= 3 ? WASI_ESUCCESS : self.fds.delete(fd) ? WASI_ESUCCESS : WASI_EBADF),
      fd_renumber(from, to) {
        const d = self.fds.get(from);
        if (!d) return WASI_EBADF;
        self.fds.set(to, d);
        if (from !== to) self.fds.delete(from);
        return WASI_ESUCCESS;
      },
      fd_sync: (fd) => (self.fds.has(fd) ? WASI_ESUCCESS : WASI_EBADF),
      fd_datasync: (fd) => (self.fds.has(fd) ? WASI_ESUCCESS : WASI_EBADF),
      fd_advise: (fd) => (self.fds.has(fd) ? WASI_ESUCCESS : WASI_EBADF),
      fd_allocate(fd, offBig, lenBig) {
        const d = self.fds.get(fd);
        if (d?.kind !== 'file') return WASI_EBADF;
        const end = Number(offBig) + Number(lenBig);
        MemVFS.ensureWritableCapacity(d.node, end);
        if (end > d.node.len) { d.node.buf.fill(0, d.node.len, end); d.node.len = end; }
        return WASI_ESUCCESS;
      },
      fd_readdir(fd, bufPtr, bufLen, cookieBig, usedPtr) {
        const dir = dirOf(fd);
        if (!dir) return WASI_EBADF;
        const dv = self._view(), u8 = self._bytes();
        const items = [['.', dir.node], ['..', dir.node], ...dir.node.entries.entries()];
        let used = 0;
        for (let i = Number(cookieBig); i < items.length; i++) {
          const [name, node] = items[i], nb = enc.encode(name);
          direntHdr.fill(0);
          direntDv.setBigUint64(0, BigInt(i + 1), true);
          direntDv.setBigUint64(8, node.ino, true);
          direntDv.setUint32(16, nb.byteLength, true);
          direntDv.setUint8(20, WasiPreview1._ft(node));
          const hCopy = Math.min(24, bufLen - used);
          u8.set(direntHdr.subarray(0, hCopy), bufPtr + used);
          used += hCopy;
          if (hCopy < 24) break;
          const nCopy = Math.min(nb.byteLength, bufLen - used);
          u8.set(nb.subarray(0, nCopy), bufPtr + used);
          used += nCopy;
          if (nCopy < nb.byteLength) break;
        }
        dv.setUint32(usedPtr, used, true);
        return WASI_ESUCCESS;
      },
      path_create_directory(dirFd, pPtr, pLen) {
        const r = parentIn(dirFd, pPtr, pLen);
        if (!r) return WASI_EBADF;
        if (!r.parent || !r.name) return WASI_ENOENT;
        if (r.parent.entries.has(r.name)) return WASI_EEXIST;
        r.parent.entries.set(r.name, self.vfs._makeDir());
        return WASI_ESUCCESS;
      },
      path_unlink_file(dirFd, pPtr, pLen) {
        const r = parentIn(dirFd, pPtr, pLen);
        if (!r) return WASI_EBADF;
        const t = r.parent?.entries.get(r.name);
        if (!t) return WASI_ENOENT;
        if (t.kind === 'dir') return WASI_EISDIR;
        r.parent.entries.delete(r.name);
        return WASI_ESUCCESS;
      },
      path_remove_directory(dirFd, pPtr, pLen) {
        const r = parentIn(dirFd, pPtr, pLen);
        if (!r) return WASI_EBADF;
        const t = r.parent?.entries.get(r.name);
        if (!t) return WASI_ENOENT;
        if (t.kind !== 'dir') return WASI_ENOTDIR;
        if (t.entries.size > 0) return WASI_ENOTEMPTY;
        r.parent.entries.delete(r.name);
        return WASI_ESUCCESS;
      },
      path_rename(oldFd, oldPtr, oldLen, newFd, newPtr, newLen) {
        const src = parentIn(oldFd, oldPtr, oldLen), dst = parentIn(newFd, newPtr, newLen);
        if (!src || !dst) return WASI_EBADF;
        const node = src.parent?.entries.get(src.name);
        if (!node || !dst.parent || !dst.name) return WASI_ENOENT;
        src.parent.entries.delete(src.name);
        dst.parent.entries.set(dst.name, node);
        return WASI_ESUCCESS;
      },
      path_readlink(dirFd, pPtr, pLen, bufPtr, bufLen, usedPtr) {
        const dir = dirOf(dirFd);
        if (!dir) return WASI_EBADF;
        const rel = self._str(pPtr, pLen), target = self.vfs.readlink(rel, dir.path);
        if (target === null) return self.vfs.resolve(rel, dir.path, false) ? WASI_EINVAL : WASI_ENOENT;
        const b = enc.encode(target), n = Math.min(b.byteLength, bufLen);
        self._bytes().set(b.subarray(0, n), bufPtr);
        self._view().setUint32(usedPtr, n, true);
        return WASI_ESUCCESS;
      },
      path_link: () => WASI_ENOTSUP,
      path_symlink(oldPtr, oldLen, dirFd, newPtr, newLen) {
        const r = parentIn(dirFd, newPtr, newLen);
        if (!r) return WASI_EBADF;
        if (!r.parent || !r.name) return WASI_ENOENT;
        if (r.parent.entries.has(r.name)) return WASI_EEXIST;
        r.parent.entries.set(r.name, self.vfs._makeSymlink(self._str(oldPtr, oldLen)));
        return WASI_ESUCCESS;
      },
      poll_oneoff(inPtr, outPtr, nsubs, nevPtr) {
        const dv = self._view(), u8 = self._bytes();
        for (let i = 0; i < nsubs; i++) {
          u8.fill(0, outPtr + i * 32, outPtr + (i + 1) * 32);
          dv.setBigUint64(outPtr + i * 32, dv.getBigUint64(inPtr + i * 48, true), true);
          dv.setUint8(outPtr + i * 32 + 10, dv.getUint8(inPtr + i * 48 + 8));
        }
        dv.setUint32(nevPtr, nsubs, true);
        return WASI_ESUCCESS;
      },
      random_get(ptr, len) {
        const dst = self._bytes().subarray(ptr >>> 0, (ptr + len) >>> 0);
        for (let off = 0; off < dst.byteLength; off += 65536) {
          crypto.getRandomValues(dst.subarray(off, Math.min(off + 65536, dst.byteLength)));
        }
        return WASI_ESUCCESS;
      },
      sched_yield: () => WASI_ESUCCESS,
      proc_exit(code) { throw new WasiExitError(code); },
      proc_raise(sig) { throw new WasiExitError(128 + (sig >>> 0)); },
    };

    const preview1 = new Proxy(base, {
      get: (t, k) => (k in t ? t[k] : typeof k === 'string' ? () => WASI_ENOSYS : undefined),
    });

    return {
      wasi_snapshot_preview1: preview1,
      wasi_unstable: preview1,
      env: {
        wasi_spawn(progPtr, argvPtr, envpPtr, cwdPtr, inPtr, outPtr, errPtr, flags) {
          if (!self.kernel) return -WASI_ENOSYS;
          self.flushStreams();
          const program = self._cstr(progPtr);
          if (!program) return -WASI_EINVAL;
          const envList = self._cstrVec(envpPtr);
          const envMap = envList
            ? Object.fromEntries(envList.filter((e) => e.indexOf('=') > 0).map((e) => [e.slice(0, e.indexOf('=')), e.slice(e.indexOf('=') + 1)]))
            : { ...self.envObj };
          return self.kernel.execSync(program, self._cstrVec(argvPtr) || [program], envMap, self._cstr(cwdPtr) || self.cwd, {
            stdinPath: self._cstr(inPtr), stdoutPath: self._cstr(outPtr), stderrPath: self._cstr(errPtr),
            flags: flags >>> 0,
            inheritFds: { 0: self.fds.get(0), 1: self.fds.get(1), 2: self.fds.get(2) },
            parentStdout: self.onStdout, parentStderr: self.onStderr,
          });
        },
      },
    };
  }
}

// ---------------------------------------------------------------------------
// Synchronous WASI Process Kernel + POSIX `sh -c` Runner
// ---------------------------------------------------------------------------

class WasiKernel {
  constructor(vfs, {
    defaultEnv = {}, storeModules = new Map(),
    onStdout = null, onStderr = null, onSpawnStart = null, onSpawnDone = null,
  } = {}) {
    this.vfs = vfs;
    this.defaultEnv = { PATH: '/run/current-system/sw/bin:/bin', HOME: '/work', TMPDIR: '/tmp', ...defaultEnv };
    this.storeModules = storeModules;
    this.inlineModules = new Map();
    this.onStdout = onStdout;
    this.onStderr = onStderr;
    this.onSpawnStart = onSpawnStart;
    this.onSpawnDone = onSpawnDone;
    this.peakMemBytes = 0;
    this._seq = 0;
  }

  _tmp(tag) { return `/tmp/.${tag}_${++this._seq}`; }

  _runShell(argv, envMap, cwd, ioCtx, depth) {
    let i = 1, cmdStr = null;
    while (i < argv.length && argv[i].startsWith('-')) {
      const a = argv[i++];
      if (a === '-c') { cmdStr = argv[i++] ?? ''; break; }
      if (a === '--') break;
    }
    if (cmdStr === null) {
      if (i >= argv.length) return 0;
      cmdStr = this.vfs.readFileText(argv[i].startsWith('/') ? argv[i] : `${cwd}/${argv[i]}`);
      if (cmdStr === null) { ioCtx.parentStderr?.(`sh: cannot open '${argv[i]}'`); return 127; }
    }

    let clean = '';
    for (let k = 0, sq = false, dq = false; k < cmdStr.length; ) {
      const c = cmdStr[k];
      if (!sq && c === '\\' && cmdStr[k + 1] === '\n') { k += 2; continue; }
      if (!sq && c === '\\' && cmdStr[k + 1] === '\r' && cmdStr[k + 2] === '\n') { k += 3; continue; }
      if (!sq && c === '\\' && k + 1 < cmdStr.length) { clean += c + cmdStr[k + 1]; k += 2; continue; }
      if (!dq && c === "'") sq = !sq; else if (!sq && c === '"') dq = !dq;
      clean += c; k++;
    }

    const sh = { env: { ...envMap }, cwd, lastStatus: 0, exitCode: null };

    const splitTop = (s, matchFn) => {
      const parts = [];
      let start = 0, sq = false, dq = false, pd = 0, bd = 0;
      for (let p = 0; p < s.length; p++) {
        const c = s[p];
        if (!sq && c === '\\' && p + 1 < s.length) { p++; continue; }
        if (!dq && c === "'") sq = !sq;
        else if (!sq && c === '"') dq = !dq;
        else if (!sq && !dq) {
          if (c === '(') pd++;
          else if (c === ')' && pd > 0) pd--;
          else if (c === '{' && (p + 1 === s.length || /\s/.test(s[p + 1]))) bd++;
          else if (c === '}' && bd > 0) bd--;
          else if (pd === 0 && bd === 0) {
            const m = matchFn(s, p);
            if (m) { parts.push({ text: s.slice(start, p), op: m.op }); p += m.len - 1; start = p + 1; }
          }
        }
      }
      parts.push({ text: s.slice(start), op: null });
      return parts;
    };

    const capture = (sub) => {
      const tmp = this._tmp('sub');
      evalScript(sub, { ...ioCtx, stdinPath: null, stdoutPath: tmp, flags: 0 });
      const text = (this.vfs.readFileText(tmp) || '').replace(/\n+$/, '');
      this.vfs.removeTree(tmp);
      return text;
    };

    const expand = (word, splitFields) => {
      const out = [];
      let cur = '', quoted = false, sq = false, dq = false;
      const push = (val, inQuote) => {
        if (inQuote || !splitFields) { cur += val; return; }
        for (const tok of val.split(/(\s+)/)) {
          if (!tok) continue;
          if (/^\s+$/.test(tok)) { if (cur.length || quoted) { out.push(cur); cur = ''; quoted = false; } }
          else cur += tok;
        }
      };
      for (let p = 0; p < word.length; ) {
        const c = word[p];
        if (sq) { if (c === "'") sq = false; else cur += c; p++; continue; }
        if (c === '\\' && p + 1 < word.length && (!dq || '"\\$`'.includes(word[p + 1]))) {
          cur += word[p + 1]; quoted = true; p += 2; continue;
        }
        if (!dq && c === "'") { sq = true; quoted = true; p++; continue; }
        if (c === '"') { dq = !dq; quoted = true; p++; continue; }
        if (c === '$' && word[p + 1] === '(') {
          let pd = 1, q = p + 2, isq = false, idq = false;
          while (q < word.length && pd > 0) {
            if (!isq && word[q] === '\\' && q + 1 < word.length) { q += 2; continue; }
            if (!idq && word[q] === "'") isq = !isq;
            else if (!isq && word[q] === '"') idq = !idq;
            else if (!isq && !idq) { if (word[q] === '(') pd++; else if (word[q] === ')') pd--; }
            q++;
          }
          push(capture(word.slice(p + 2, q - 1)), dq); p = q; continue;
        }
        if (c === '`') {
          let q = p + 1;
          while (q < word.length && word[q] !== '`') { if (word[q] === '\\') q++; q++; }
          push(capture(word.slice(p + 1, q)), dq); p = Math.min(word.length, q + 1); continue;
        }
        if (c === '$') {
          const n = word[p + 1];
          if (n === '?') { push(String(sh.lastStatus), dq); p += 2; continue; }
          if (n === '{') {
            const end = word.indexOf('}', p + 2);
            if (end !== -1) {
              const k = word.slice(p + 2, end);
              push(k === '?' ? String(sh.lastStatus) : (sh.env[k] ?? ''), dq);
              p = end + 1; continue;
            }
          }
          if (n && /[A-Za-z_]/.test(n)) {
            let q = p + 2;
            while (q < word.length && /[A-Za-z0-9_]/.test(word[q])) q++;
            push(sh.env[word.slice(p + 1, q)] ?? '', dq); p = q; continue;
          }
        }
        cur += c; p++;
      }
      if (cur.length || quoted) out.push(cur);
      return out;
    };

    const parseSeg = (seg, baseIo) => {
      const tokens = [];
      let { stdinPath: inP, stdoutPath: outP, stderrPath: errP, flags = 0 } = baseIo;
      const readWord = (p) => {
        const s0 = p;
        let sq = false, dq = false, pd = 0;
        for (; p < seg.length; p++) {
          const c = seg[p];
          if (!sq && c === '\\' && p + 1 < seg.length) { p++; continue; }
          if (!dq && c === "'") sq = !sq;
          else if (!sq && c === '"') dq = !dq;
          else if (!sq && !dq) {
            if (c === '(') pd++;
            else if (c === ')' && pd > 0) pd--;
            else if (pd === 0 && (/\s/.test(c) || c === '>' || c === '<' ||
              (p > s0 && /[0-9]/.test(c) && (seg[p + 1] === '>' || seg[p + 1] === '<')))) break;
          }
        }
        return [seg.slice(s0, p), p];
      };
      for (let p = 0; p < seg.length; ) {
        while (p < seg.length && /\s/.test(seg[p])) p++;
        if (p >= seg.length || seg[p] === '#') break;
        const fd = /[0-9]/.test(seg[p]) && (seg[p + 1] === '>' || seg[p + 1] === '<') ? Number(seg[p++]) : -1;
        if (fd === 2 && seg.slice(p, p + 3) === '>&1') { flags |= SPAWN_ERR_TO_OUT; p += 3; continue; }
        if (seg[p] === '>' || seg[p] === '<') {
          const isIn = seg[p] === '<', app = !isIn && seg[p + 1] === '>';
          p += app ? 2 : 1;
          while (p < seg.length && /\s/.test(seg[p])) p++;
          const [w, np] = readWord(p); p = np;
          const target = expand(w, false)[0] || '';
          if (isIn) inP = target;
          else if (fd === 2) { errP = target; flags = app ? (flags | SPAWN_ERR_APPEND) : (flags & ~SPAWN_ERR_APPEND); }
          else { outP = target; flags = app ? (flags | SPAWN_OUT_APPEND) : (flags & ~SPAWN_OUT_APPEND); }
          continue;
        }
        const [w, np] = readWord(p); p = np;
        if (w) tokens.push(w);
      }
      return { tokens, io: { ...baseIo, stdinPath: inP, stdoutPath: outP, stderrPath: errP, flags } };
    };

    const execCmd = (seg, curIo) => {
      const t = seg.trim();
      if (!t || t.startsWith('#')) return 0;
      if (t.startsWith('{') && (t.length === 1 || /\s/.test(t[1]))) {
        let bd = 1, pd = 0, sq = false, dq = false, end = -1;
        for (let p = 1; p < t.length; p++) {
          const c = t[p];
          if (!sq && c === '\\') { p++; continue; }
          if (!dq && c === "'") sq = !sq;
          else if (!sq && c === '"') dq = !dq;
          else if (!sq && !dq) {
            if (c === '(') pd++; else if (c === ')' && pd > 0) pd--;
            else if (!pd && c === '{' && (p + 1 === t.length || /\s/.test(t[p + 1]))) bd++;
            else if (!pd && c === '}' && --bd === 0) { end = p; break; }
          }
        }
        if (end !== -1) {
          const gIo = { ...parseSeg(t.slice(end + 1), curIo).io };
          for (const [key, bit] of [['stdoutPath', SPAWN_OUT_APPEND], ['stderrPath', SPAWN_ERR_APPEND]]) {
            if (gIo[key] && !(gIo.flags & bit)) {
              this.vfs.writeFile(gIo[key].startsWith('/') ? gIo[key] : `${sh.cwd}/${gIo[key]}`, new Uint8Array(0), false);
              gIo.flags |= bit;
            }
          }
          return evalScript(t.slice(1, end), gIo);
        }
      }

      const { tokens, io } = parseSeg(t, curIo), assigns = [], cmdArgv = [];
      let ti = 0;
      while (ti < tokens.length && /^[A-Za-z_][A-Za-z0-9_]*=/.test(tokens[ti])) {
        const eq = tokens[ti].indexOf('=');
        assigns.push([tokens[ti].slice(0, eq), expand(tokens[ti].slice(eq + 1), false)[0] || '']);
        ti++;
      }
      for (; ti < tokens.length; ti++) cmdArgv.push(...expand(tokens[ti], true));
      if (!cmdArgv.length) { for (const [k, v] of assigns) sh.env[k] = v; return sh.lastStatus; }

      const [cmd, arg1] = cmdArgv;
      if (cmd === ':') return 0;
      if (cmd === 'exit') return (sh.exitCode = arg1 ? (parseInt(arg1, 10) & 0xff) : sh.lastStatus);
      if (cmd === 'cd') {
        const r = this.vfs.resolveWithPath(arg1 || sh.env.HOME || '/work', sh.cwd, true);
        if (r?.node.kind !== 'dir') return 1;
        sh.cwd = sh.env.PWD = r.path;
        return 0;
      }
      if (cmd === 'export') {
        for (const a of cmdArgv.slice(1)) { const eq = a.indexOf('='); if (eq > 0) sh.env[a.slice(0, eq)] = a.slice(eq + 1); }
        return 0;
      }
      if (cmd === 'unset') { for (const a of cmdArgv.slice(1)) delete sh.env[a]; return 0; }
      const env = assigns.length ? { ...sh.env, ...Object.fromEntries(assigns) } : sh.env;
      const rc = this.execSync(cmd, cmdArgv, env, sh.cwd, { ...io, depth: depth + 1 });
      return rc < 0 ? 127 : rc;
    };

    const evalPipe = (seg, curIo) => {
      const stages = splitTop(seg, (s, p) => (s[p] === '|' && s[p + 1] !== '|' ? { op: '|', len: 1 } : null));
      if (stages.length === 1) return execCmd(stages[0].text, curIo);
      let prev = null, rc = 0;
      for (let idx = 0; idx < stages.length; idx++) {
        const last = idx === stages.length - 1, next = last ? null : this._tmp('pipe');
        rc = execCmd(stages[idx].text, {
          ...curIo, stdinPath: idx === 0 ? curIo.stdinPath : prev,
          stdoutPath: last ? curIo.stdoutPath : next, flags: last ? curIo.flags : 0,
        });
        if (prev) this.vfs.removeTree(prev);
        prev = next;
      }
      return rc;
    };

    const evalAndOr = (seg, curIo) => {
      const items = splitTop(seg, (s, p) =>
        s[p] === '&' && s[p + 1] === '&' ? { op: '&&', len: 2 } :
        s[p] === '|' && s[p + 1] === '|' ? { op: '||', len: 2 } : null
      );
      let op = null, rc = sh.lastStatus;
      for (const it of items) {
        if (!op || (op === '&&' && rc === 0) || (op === '||' && rc !== 0)) sh.lastStatus = rc = evalPipe(it.text, curIo);
        if (sh.exitCode !== null) return sh.exitCode;
        op = it.op;
      }
      return rc;
    };

    const evalScript = (script, curIo) => {
      let rc = 0;
      for (const st of splitTop(script, (s, p) => (s[p] === ';' || s[p] === '\n' ? { op: ';', len: 1 } : null))) {
        if (st.text.trim()) rc = evalAndOr(st.text, curIo);
        if (sh.exitCode !== null) return sh.exitCode;
      }
      return rc;
    };

    return evalScript(clean, ioCtx);
  }

  _findBin(program, envMap, cwd) {
    if (program.includes('/')) {
      const e = this.vfs.resolveWithPath(program, cwd, true);
      return e?.node.kind === 'file' ? e : null;
    }
    for (const dir of (envMap.PATH || this.defaultEnv.PATH).split(':')) {
      if (!dir) continue;
      const e = this.vfs.resolveWithPath(`${dir.replace(/\/+$/, '')}/${program}`, '/', true);
      if (e?.node.kind === 'file') return e;
    }
    return null;
  }

  execSync(program, argv, envMap = {}, cwd = '/work', opts = {}) {
    const { stdinPath = null, stdoutPath = null, stderrPath = null, flags = 0,
      inheritFds = null, parentStdout = null, parentStderr = null, depth = 0 } = opts;
    if (depth > 32) return -WASI_ELOOP;
    const entry = this._findBin(program, envMap, cwd);
    if (!entry) return -WASI_ENOENT;

    MemVFS.materializeNode(entry.node);
    const bytes = entry.node.buf.subarray(0, entry.node.len);
    const childArgv = argv?.length ? [...argv] : [program];
    const mergedEnv = { ...this.defaultEnv, ...envMap, PWD: cwd };
    let mod = null;

    if (bytes.byteLength >= 4 && bytes[0] === 0 && bytes[1] === 0x61 && bytes[2] === 0x73 && bytes[3] === 0x6d) {
      mod = this.inlineModules.get(entry.node.ino);
      if (!mod) this.inlineModules.set(entry.node.ino, (mod = new WebAssembly.Module(bytes)));
    } else if (bytes.byteLength >= 2 && bytes[0] === 0x23 && bytes[1] === 0x21) {
      const nl = bytes.indexOf(0x0a);
      const parts = dec.decode(nl === -1 ? bytes : bytes.subarray(0, nl)).slice(2).trim().split(/\s+/).filter(Boolean);
      if (parts[0] === '/nix/store-exec' && parts[1]) {
        if (parts[1] === 'sh') return this._runShell(childArgv, mergedEnv, cwd, opts, depth);
        mod = this.storeModules.get(parts[1]);
        if (!mod) { (parentStderr || this.onStderr)?.(`wasi_spawn: module '${parts[1]}' not loaded`); return -WASI_ENOENT; }
      } else if (parts.length) {
        return this.execSync(parts[0], [...parts, entry.path, ...childArgv.slice(1)], envMap, cwd, { ...opts, depth: depth + 1 });
      }
    }
    if (!mod) return -WASI_ENOENT;

    const tool = (childArgv[0] || program).split('/').pop();
    if (entry.path.split('/').pop() !== tool && childArgv[1] === tool) childArgv.splice(1, 1);
    const hook = this.onSpawnStart?.(tool, childArgv) || null;
    const child = new WasiPreview1(this.vfs, {
      args: childArgv, env: mergedEnv, cwd,
      onStdout: hook?.onStdout || parentStdout || this.onStdout,
      onStderr: hook?.onStderr || parentStderr || this.onStderr,
      kernel: this, inheritFds, stdinPath, stdoutPath, stderrPath, spawnFlags: flags,
    });

    const t0 = performance.now();
    const instance = new WebAssembly.Instance(mod, child.createImports());
    child.memory = instance.exports.memory;
    let code = 0;
    try {
      instance.exports._start();
    } catch (err) {
      if (err instanceof WasiExitError) code = err.code;
      else { child.flushStreams(); throw err; }
    }
    child.flushStreams();
    const mem = child.memory ? child.memory.buffer.byteLength : 0;
    if (mem > this.peakMemBytes) this.peakMemBytes = mem;
    this.onSpawnDone?.(tool, childArgv, code, Math.round(performance.now() - t0), mem);
    return code & 0xff;
  }
}

// ---------------------------------------------------------------------------
// Static Nix Store Asset Loader & Parallel HTTP/2 Auto-Prefetch
// ---------------------------------------------------------------------------

const assetCache = { baseUrl: '.', systemConfig: null, storeFiles: new Map(), coldFetchCount: 0, modules: new Map() };
const assetUrl = (rel) => `${String(assetCache.baseUrl || '.').replace(/\/+$/, '')}/${String(rel).replace(/^\/+/, '')}`;

function fetchStoreFileSync(vfsPath) {
  const hit = assetCache.storeFiles.get(vfsPath);
  if (hit) return hit;
  assetCache.coldFetchCount++;
  const xhr = new XMLHttpRequest();
  xhr.open('GET', assetUrl(vfsPath), false);
  xhr.responseType = 'arraybuffer';
  xhr.send(null);
  if (xhr.status < 200 || xhr.status >= 300 || !xhr.response) throw new Error(`Lazy fetch failed for ${vfsPath}: HTTP ${xhr.status}`);
  const bytes = new Uint8Array(xhr.response);
  assetCache.storeFiles.set(vfsPath, bytes);
  return bytes;
}

async function loadSystemConfig() {
  if (!assetCache.systemConfig) {
    const res = await fetch(assetUrl('system.json'));
    if (!res.ok) throw new Error(`Failed to fetch system.json: HTTP ${res.status}`);
    assetCache.systemConfig = await res.json();
  }
  return assetCache.systemConfig;
}

function populateSystemVfs(vfs, sys, mtimeNs = 1700000000000000000n) {
  const fs = sys?.fs || {};
  for (const d of fs.dirs || []) vfs.mkdirp(d, mtimeNs);
  for (const [p, key] of Object.entries(fs.stubs || {})) vfs.writeFile(p, `#!/nix/store-exec ${key}\n`, true, mtimeNs);
  for (const [prefix, entries] of Object.entries(fs.trees || {})) {
    const base = prefix === '/' ? '' : prefix.replace(/\/+$/, '');
    for (const [rel, sz] of Object.entries(entries)) {
      const p = `${base}/${rel}`, hit = assetCache.storeFiles.get(p);
      if (hit) vfs.writeFile(p, hit, true, mtimeNs);
      else vfs.writeLazyFile(p, Number(sz) || 0, p, fetchStoreFileSync, mtimeNs);
    }
  }
  for (const [dst, target] of Object.entries(fs.symlinks || {})) vfs.symlink(dst, target, mtimeNs);
}

function selectPrefetchPaths(sys, { threads = false } = {}) {
  const want = new Set(Array.isArray(sys?.prefetch) ? sys.prefetch : []);
  for (const [prefix, entries] of Object.entries(sys?.fs?.trees || {})) {
    const base = prefix === '/' ? '' : prefix.replace(/\/+$/, '');
    for (const rel of Object.keys(entries)) {
      if (/\.(a|o)$/.test(rel)) {
        const p = `${base}/${rel}`;
        if (p.includes('-threads/') === Boolean(threads)) want.add(p);
      }
    }
  }
  return [...want].filter((p) => !assetCache.storeFiles.has(p));
}

async function prefetchSysrootFiles(sys, { threads = false } = {}, onStep = null) {
  const paths = selectPrefetchPaths(sys, { threads });
  if (!paths.length) return 0;
  let cursor = 0, done = 0, bytes = 0;
  await Promise.all(Array.from({ length: Math.min(24, paths.length) }, async () => {
    while (cursor < paths.length) {
      const p = paths[cursor++], res = await fetch(assetUrl(p));
      if (!res.ok) throw new Error(`Failed to prefetch ${p}: HTTP ${res.status}`);
      const u8 = new Uint8Array(await res.arrayBuffer());
      assetCache.storeFiles.set(p, u8);
      bytes += u8.byteLength;
      if (onStep && (++done === paths.length || done % 32 === 0)) onStep(done, paths.length, bytes);
    }
  }));
  return paths.length;
}

async function loadStoreModule(key, emit = null, logTool = 'wasi') {
  if (assetCache.modules.has(key)) return assetCache.modules.get(key);
  const sys = await loadSystemConfig(), spec = sys.store?.[key];
  if (!spec?.file) throw new Error(`Store executable '${key}' missing in system.json`);
  const t0 = performance.now(), res = await fetch(assetUrl(spec.file));
  if (!res.ok) throw new Error(`Failed to fetch ${spec.file}: HTTP ${res.status}`);
  const stream = typeof WebAssembly.compileStreaming === 'function' && (res.headers.get('content-type') || '').toLowerCase().includes('application/wasm');
  const mod = stream ? await WebAssembly.compileStreaming(res) : await WebAssembly.compile(new Uint8Array(await res.arrayBuffer()));
  emit?.({ type: 'log', tool: logTool, line: `${key}.wasm ready (${stream ? 'compileStreaming' : 'compile'} ${Math.round(performance.now() - t0)}ms)` });
  assetCache.modules.set(key, mod);
  return mod;
}

const WasiRuntime = {
  enc, dec, WasiExitError, MemVFS, WasiPreview1, WasiKernel, assetCache, assetUrl,
  fetchStoreFileSync, loadSystemConfig, populateSystemVfs,
  selectPrefetchPaths, prefetchSysrootFiles, loadStoreModule, probeWasmRuntimeMs,
};

if (typeof globalThis !== 'undefined') globalThis.WasiRuntime = WasiRuntime;
if (typeof module !== 'undefined' && module.exports) module.exports = WasiRuntime;
})();
