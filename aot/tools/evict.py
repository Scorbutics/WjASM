# Drop files from the page cache (clean pages), so the next read comes from disk.
#   python3 aot/tools/evict.py <file or dir>...
import os,sys
for p in sys.argv[1:]:
    paths=[p] if os.path.isfile(p) else [os.path.join(d,f) for d,_,fs in os.walk(p) for f in fs]
    for f in paths:
        try:
            fd=os.open(f,os.O_RDONLY); os.posix_fadvise(fd,0,0,os.POSIX_FADV_DONTNEED); os.close(fd)
        except Exception: pass
