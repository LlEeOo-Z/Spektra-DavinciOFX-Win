"""Time the normal export in a fresh process; retain only the verified profiled sample."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

import av

HERE = Path(__file__).resolve().parent


def video_hash(path):
    digest = hashlib.sha256()
    with av.open(str(path)) as container:
        for pkt in container.demux(container.streams.video[0]):
            digest.update(bytes(pkt))
    return digest.hexdigest()


def main():
    with tempfile.TemporaryDirectory(dir=HERE) as scratch:
        dest = Path(scratch)/'normal.mp4'
        meta = json.loads((HERE/'keyed.json').read_text())
        argv = [sys.executable,'-s',str(HERE.parent/'video.py'),str(HERE/'input.mp4'),str(dest),
                '--method','compressed','--settings',*map(str,meta['settings']),'--end',*map(str,meta['end'])]
        t = time.perf_counter()
        subprocess.run(argv,check=True)
        launch_s = time.perf_counter()-t
        result = json.loads(dest.with_suffix('.json').read_text())
        checksum = video_hash(dest)
        assert checksum==video_hash(HERE/'keyed.mp4')
        result.update(process_wall_s=launch_s,video_packet_sha256=checksum)
        (HERE/'normal.json').write_text(json.dumps(result,indent=1))


if __name__=='__main__':
    main()

