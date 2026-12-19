// socketpair(AF_UNIX, SOCK_STREAM), which Emscripten lacks: each end is one descriptor over two of its pipes, one per
// direction. Used by rt/bionic_posix.inc. Link: --js-library.
addToLibrary({
  $ecvPair__deps: ['$FS', '$PIPEFS'],
  $ecvPair: {
    // The end's halves, as the streams PIPEFS expects.
    end(inn, out) {
      var node = FS.createNode(PIPEFS.root, PIPEFS.nextname(), {{{ cDefs.S_IFSOCK }}} | 0o777, 0);
      node.ecvPair = { refs: 1, inDone: false, outDone: false,
        inn: { node: { pipe: inn }, flags: {{{ cDefs.O_RDONLY }}} }, out: { node: { pipe: out }, flags: {{{ cDefs.O_WRONLY }}} } };
      return FS.createStream({ path: node.name, node, flags: {{{ cDefs.O_RDWR }}}, seekable: false, stream_ops: ecvPair.ops }).fd;
    },
    shut(p, inn, out) {
      if (inn && !p.inDone) p.inDone = true, PIPEFS.stream_ops.close(p.inn);
      if (out && !p.outDone) p.outDone = true, PIPEFS.stream_ops.close(p.out);
    },
    of: (fd) => FS.getStream(fd)?.node?.ecvPair,
    ops: {
      getattr(stream) {
        var t = new Date(0);
        return { dev: 8, ino: stream.node.id, mode: stream.node.mode, nlink: 1, uid: 0, gid: 0, rdev: 0, size: 0,
          atime: t, mtime: t, ctime: t, blksize: 4096, blocks: 0 };
      },
      poll(stream) {
        var p = stream.node.ecvPair, mask = 0, inn = p.inn.node.pipe, out = p.out.node.pipe;
        if (p.inDone || inn.writeClosed || PIPEFS.queuedBytes(inn)) mask |= {{{ cDefs.POLLIN }}} | {{{ cDefs.POLLRDNORM }}};
        if (p.outDone || out.readClosed || PIPEFS.queuedBytes(out) <= 61440) mask |= {{{ cDefs.POLLOUT }}} | {{{ cDefs.POLLWRNORM }}};
        if ((p.inDone || inn.writeClosed) && (p.outDone || out.readClosed)) mask |= {{{ cDefs.POLLHUP }}};
        return mask;
      },
      dup(stream) { stream.node.ecvPair.refs++; },
      close(stream) {
        var p = stream.node.ecvPair;
        if (!--p.refs) ecvPair.shut(p, true, true);
      },
      ioctl(stream, request, argp) {
        var p = stream.node.ecvPair;
        return p.inDone ? {{{ cDefs.EINVAL }}} : PIPEFS.stream_ops.ioctl(p.inn, request, argp);
      },
      fsync() { return {{{ cDefs.EINVAL }}}; },
      read(stream, buffer, offset, length) {
        var p = stream.node.ecvPair;
        return p.inDone ? 0 : PIPEFS.stream_ops.read(p.inn, buffer, offset, length);
      },
      write(stream, buffer, offset, length) {
        var p = stream.node.ecvPair;
        if (p.outDone) throw new FS.ErrnoError({{{ cDefs.EPIPE }}});
        p.out.flags = {{{ cDefs.O_WRONLY }}} | (stream.flags & {{{ cDefs.O_NONBLOCK }}});
        return PIPEFS.stream_ops.write(p.out, buffer, offset, length);
      },
    },
  },
  ecv_socketpair__deps: ['$ecvPair', '$FS', '$PIPEFS'],
  ecv_socketpair__proxy: 'sync',
  ecv_socketpair: (fds, nonblock) => {
    var pipes = [0, 1].map(() => {
      var p = PIPEFS.createPipe(), pipe = FS.getStream(p.readable_fd).node.pipe;
      FS.closeStream(p.readable_fd), FS.closeStream(p.writable_fd);  // (the pipe itself stays open)
      return pipe;
    });
    for (var i = 0; i < 2; i++) {
      var fd = ecvPair.end(pipes[i], pipes[1 - i]);
      if (nonblock) FS.getStream(fd).flags |= {{{ cDefs.O_NONBLOCK }}};
      HEAP32[(fds >> 2) + i] = fd;
    }
  },
  // Whether fd is an end of a pair; how: the halves to shut down (1 reading, 2 writing), or 0.
  ecv_pair_end__deps: ['$ecvPair'],
  ecv_pair_end__proxy: 'sync',
  ecv_pair_end: (fd, how) => {
    var p = ecvPair.of(fd);
    if (p && how) ecvPair.shut(p, how & 1, how & 2);
    return p ? 1 : 0;
  },
});
