"""Real HEVC recordings for tests/full/camera.py, from public archives (Zenodo files are CC BY 4.0) into corpus/camera_dl.
Whole small files; of huge ones the first 40 MB of mdat plus the original moov, which decodes normally up to there."""
import struct,urllib.request as U,os
from concurrent.futures import ThreadPoolExecutor
os.makedirs(D:=os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),"corpus","camera_dl"),exist_ok=True); os.chdir(D)
Z="https://zenodo.org/api/records/%s/files/%s/content"; G="https://raw.githubusercontent.com/"
F=dict(hero10=Z%(18300487,"GX011036.MP4"),hero12_10bit=Z%(19196684,"GX017154_W001_1.MP4"),hero12=Z%(19190543,"GX011242_W006_3.MP4"),hero9=Z%(18835784,"GX010620.MP4"),
 iphone14pro=Z%(17009070,"IMG_9185.MOV"),iphone16promax_4k=Z%(25300170,"IMG_5563.MOV"),ipadpro=Z%(20145756,"IMG_0504.MOV"),iphone17pro_portrait=Z%(23045467,"IMG_6541.MOV"),
 iphone12pro=G+"immich-app/test-assets/HEAD/videos/train.mov",pixel6pro=G+"immich-app/test-assets/HEAD/videos/waterfall.mp4",iphone14pro_live=G+"drewnoakes/metadata-extractor-images/HEAD/mov/apple-livephoto-quicktime.mov",iphone12mini_dv="https://fate-suite.ffmpeg.org/hevc/dv84.mov")
def rng(u,a,b):
    r=U.urlopen(U.Request(u,headers={"User-Agent":"sample-finder","Range":f"bytes={a}-{b}"}),timeout=60)
    if r.status!=206: raise RuntimeError("no range support")
    return r.read(),int(r.headers["Content-Range"].split("/")[1])
def one(it):
    n,u=it; ext=".mov" if ".mov" in u.lower() else ".mp4"; out=n+ext
    if os.path.exists(out): return n,"have"
    try:
        h,total=rng(u,0,65535)
        if total<80e6: d=U.urlopen(U.Request(u,headers={"User-Agent":"sample-finder"}),timeout=60).read(); open(out,"wb").write(d); return n,len(d)
        p=0; head=b""; moov=b""; mdat=None
        while p<total:
            b=rng(u,p,p+15)[0]; s,t=struct.unpack(">I4s",b[:8]); hl=8
            if s==1: s=struct.unpack(">Q",b[8:16])[0]; hl=16
            s=s or total-p
            if t==b"mdat" and mdat is None: mdat=(p,hl); body=rng(u,p+hl,p+hl+40_000_000-1)[0]
            elif t==b"moov": moov=rng(u,p,p+s-1)[0]
            elif mdat is None: head+=rng(u,p,p+s-1)[0]
            p+=s
        assert len(head)==mdat[0]
        hd=struct.pack(">I4sQ",1,b"mdat",16+len(body)) if mdat[1]==16 else struct.pack(">I4s",8+len(body),b"mdat")
        open(out,"wb").write(head+hd+body+moov); return n,"part",len(moov)
    except Exception as e: return n,"ERR",str(e)[:90]
with ThreadPoolExecutor(7) as ex:
    for r in ex.map(one,F.items()): print(*r,flush=True)
