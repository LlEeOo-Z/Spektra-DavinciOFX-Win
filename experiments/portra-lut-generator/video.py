"""Standalone BT.709 SDR video grader. Example: python video.py in.mp4 out.mp4 --settings EV Y M"""
from pathlib import Path
import argparse
import json
import sys
import time
from collections import defaultdict
sys.path.insert(0,str(Path(__file__).resolve().parent))
import av
import numpy as np
import torch
from runtime import Colorizer, lookup
from display_look import NaturalLook

MATRIX = [[.627404,.329283,.043313],[.069097,.919540,.011362],[.016391,.088013,.895595]]
SCAN_SETTINGS = (-1.4918031692504883,-.9218999743461609,.3248741924762726)


def linearize(v):
    return torch.where(v<.081,v/4.5,((v+.099)/1.099).pow(1/.45))


def encode(v):
    v = v.clamp(0,1)
    return torch.where(v<.018,4.5*v,1.099*v.pow(.45)-.099)


def rgb_array(frame):
    return frame.reformat(format='rgb48le',src_colorspace='ITU709',
                          dst_color_range='JPEG').to_ndarray()


def natural_codes(display, scene_709, printed_2020):
    # Bound the temporary RGB and Oklab arrays at 4K and above.
    codes = torch.empty(scene_709.shape,device=scene_709.device,dtype=torch.uint16)
    for row in range(0,len(scene_709),512):
        block = slice(row,row+512)
        codes[block] = (encode(display(scene_709[block],printed_2020[block]))*65535).round().to(torch.uint16)
    return codes


@torch.inference_mode()
def render(source, dest, settings, endpoint=None, method='learned', profile=False, *,
           look='scan', tone=.68, colour=.45, bit_depth=8):
    if dest.exists():
        raise FileExistsError(dest)
    started = time.perf_counter()
    grader = Colorizer(method=method)
    matrix = torch.tensor(MATRIX,device='cuda').T.contiguous()
    inverse = torch.linalg.inv(matrix)
    display = NaturalLook(inverse,tone=tone,colour=colour) if look=='natural' else None
    pix_fmt = {8:'yuv420p',10:'yuv420p10le'}[bit_depth]
    count = 0
    change_ms = []
    stages = defaultdict(list)
    def stamp():
        if profile:
            torch.cuda.synchronize()
            return time.perf_counter()
    def mark(stage,prior):
        if profile:
            now = stamp()
            stages[stage].append((now-prior)*1000)
            return now
    temp = dest.with_name(dest.stem+'.partial.mp4')
    if temp.exists():
        raise FileExistsError(temp)
    try:
        with av.open(str(source)) as inp, av.open(str(temp),'w') as out:
            video = inp.streams.video[0]
            ctx = video.codec_context
            if (ctx.color_trc,ctx.color_primaries,ctx.colorspace)!=(1,1,1):
                raise ValueError('This prototype expects tagged BT.709 SDR')
            dst = out.add_stream('libx264',rate=video.average_rate,options={'preset':'veryfast','crf':'17'})
            dst.width,dst.height,dst.pix_fmt = video.width,video.height,pix_fmt
            dst.time_base = dst.codec_context.time_base = video.time_base
            dst.codec_context.color_primaries = dst.codec_context.colorspace = dst.codec_context.color_trc = 1
            dst.codec_context.color_range = 1
            audio = {s.index:out.add_stream_from_template(s) for s in inp.streams.audio}
            if endpoint is not None and video.frames<2:
                raise ValueError('Keyframe ramp requires known frame count')
            for packet in inp.demux(video,*inp.streams.audio):
                if packet.stream.index in audio:
                    if packet.dts is not None:
                        packet.stream = audio[packet.stream.index]
                        out.mux(packet)
                    continue
                tick = stamp()
                frames = packet.decode()
                mark('decode',tick)
                for frame in frames:
                    p = settings if endpoint is None else np.asarray(settings)+(np.asarray(endpoint)-settings)*count/(video.frames-1)
                    if tuple(p)!=grader.key:
                        torch.cuda.synchronize()
                        t = time.perf_counter()
                        table = grader.configure(p)
                        torch.cuda.synchronize()
                        change_ms.append((time.perf_counter()-t)*1000)
                    tick = stamp()
                    host_rgb = torch.from_numpy(rgb_array(frame))
                    tick = mark('yuv_to_rgb48',tick)
                    rgb = host_rgb.cuda()
                    tick = mark('upload',tick)
                    scene_709 = linearize(rgb.float()/65535)
                    scene = scene_709 @ matrix
                    tick = mark('input_colour',tick)
                    graded = lookup(table,scene)
                    tick = mark('lookup',tick)
                    if display:
                        codes_gpu = natural_codes(display,scene_709,graded)
                    else:
                        codes_gpu = (encode(graded @ inverse)*65535).round().to(torch.uint16)
                    tick = mark('output_colour',tick)
                    codes = codes_gpu.cpu().numpy()
                    tick = mark('readback',tick)
                    if count==0:
                        first_rgb_s = time.perf_counter()-started
                    dst_frame = av.VideoFrame.from_ndarray(codes,format='rgb48le').reformat(
                        format=pix_fmt,dst_colorspace='ITU709',src_color_range='JPEG',dst_color_range='MPEG')
                    dst_frame.time_base,dst_frame.pts = frame.time_base,frame.pts
                    tick = mark('rgb48_to_yuv',tick)
                    for pkt in dst.encode(dst_frame):
                        out.mux(pkt)
                    mark('encode_mux',tick)
                    count += 1
            tick = stamp()
            for pkt in dst.encode(None):
                out.mux(pkt)
            mark('encode_mux',tick)
        if not count:
            raise ValueError('Empty input video')
        temp.rename(dest)
    except BaseException:
        temp.unlink(missing_ok=True)
        raise
    report = dict(source=source.name,frames=count,seconds=time.perf_counter()-started,
                  updates=grader.updates,update_ms=change_ms,settings=list(settings),
                  end=endpoint,method=method,engine_imported='oracle' in sys.modules,
                  look=look,tone=tone,colour=colour,bit_depth=bit_depth,
                  first_host_rgb_s=first_rgb_s,profile_stage_ms=stages)
    dest.with_suffix('.json').write_text(json.dumps(report,indent=2))
    print({k:v for k,v in report.items() if k not in ('update_ms','profile_stage_ms')},flush=True)


if __name__=='__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('source',type=Path)
    parser.add_argument('dest',type=Path)
    parser.add_argument('--look',choices=['scan','natural'],default='scan')
    parser.add_argument('--settings',type=float,nargs=3,metavar=('EV','Y','M'))
    parser.add_argument('--end',type=float,nargs=3)
    parser.add_argument('--method',choices=['learned','linear','cubic','compressed'])
    parser.add_argument('--tone',type=float,default=.68,help='Natural look print lightness strength')
    parser.add_argument('--colour',type=float,default=.45,help='Natural look print colour strength')
    parser.add_argument('--bit-depth',type=int,choices=[8,10])
    parser.add_argument('--profile',action='store_true')
    args = parser.parse_args()
    natural = args.look=='natural'
    settings = args.settings or ((0.,0.,0.) if natural else SCAN_SETTINGS)
    method = args.method or ('cubic' if natural else 'learned')
    bit_depth = args.bit_depth or (10 if natural else 8)
    render(args.source,args.dest,settings,args.end,method,args.profile,look=args.look,
           tone=args.tone,colour=args.colour,bit_depth=bit_depth)

