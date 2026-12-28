"""The web site the browser tests visit (tools/test-image.py), served on this PC.

Pages tell the server what they found (/report?name=...&...), so a test reads
results instead of guessing them from pixels. Nothing here is on the internet.

  /page.html        a plain green page
  /login            signs in: a session cookie (no expiry) and a lasting one
  /whoami           a page; the server notes the cookies it came with
  /features.html    WebSocket, fetch, storage; which audio and video it can play
  /grow.html        makes many growing JavaScript objects (once crashed the web process)
  /download.html    a link to /file.bin (an attachment)
  /opener.html      opens /popup.html, which signs in through window.opener
  /media.html?src=  plays a clip from tools/test-media when tapped
  /full.html        a full-screen element when tapped
"""
import base64
import hashlib
import http.server
import os
import re
import struct
import threading
import urllib.parse

MEDIA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "test-media")
TYPES = {".webm": "video/webm", ".mp4": "video/mp4", ".mp3": "audio/mpeg", ".wav": "audio/wav", ".bin": "application/octet-stream"}
FILE_BIN = bytes(range(256)) * 400

HEAD = """<!DOCTYPE html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width'><title>%s</title>
<style>body{margin:0;font:20px sans-serif;background:%s;color:#fff}
.big{display:flex;align-items:center;justify-content:center;height:60vh;width:100%%;font-size:32px;color:#fff;text-decoration:none}</style>
<script>function report(name,o){fetch('/report?name='+name+'&'+new URLSearchParams(o),{cache:'no-store'})}</script></head><body>"""

PAGES = {
    "/page.html": ("Test page", "rgb(30,160,90)", "<div class=big>Hello</div>"),
    "/other.html": ("Other page", "rgb(40,80,200)", "<div class=big>Other</div>"),
    "/whoami": ("Who am I", "rgb(120,60,160)", "<div class=big>Who am I</div>"),
    "/links.html": ("Links", "rgb(200,120,30)", "<a class=big href=/other.html>Next page</a>"),
    "/features.html": ("Features", "rgb(60,60,60)", """<div class=big id=d>...</div><script>
(async()=>{const r={};
 r.ws=await new Promise(f=>{const w=new WebSocket('ws://'+location.host+'/ws');w.onopen=()=>w.send('ping');
  w.onmessage=e=>f(e.data);w.onerror=()=>f('error');setTimeout(()=>f('timeout'),8000)});
 r.fetch=(await (await fetch('/page.html')).text()).includes('Hello');
 localStorage.setItem('k','v');r.storage=localStorage.getItem('k');
 r.idb=await new Promise(f=>{const q=indexedDB.open('t',1);q.onsuccess=()=>f(true);q.onerror=()=>f(false)});
 r.wasm=typeof WebAssembly;r.mse=typeof (window.MediaSource||window.ManagedMediaSource);
 let v=document.createElement('video'),a=document.createElement('audio');
 if(!v.canPlayType)v=a={canPlayType:()=>'no player'}; /* an engine without media */
 r.h264=v.canPlayType('video/mp4; codecs="avc1.42E01E, mp4a.40.2"');r.vp9=v.canPlayType('video/webm; codecs="vp9, opus"');
 r.vp8=v.canPlayType('video/webm; codecs="vp8, vorbis"');r.mp3=a.canPlayType('audio/mpeg');r.aac=a.canPlayType('audio/mp4; codecs="mp4a.40.2"');
 r.width=innerWidth;r.height=innerHeight;r.dpr=devicePixelRatio;r.zone=Intl.DateTimeFormat().resolvedOptions().timeZone+' '+new Date().getTimezoneOffset();
 report('features',r);d.textContent='done';document.body.style.background='rgb(30,160,90)'})()</script>"""),
    # Property storage of every size, up to the last bytes of the engine's memory chunks (patches/webkitgtk/0002)
    "/grow.html": ("Grow", "rgb(60,60,60)", """<div class=big id=d>...</div><script>
let kept=[],n=0;(function grow(){for(let i=0;i<4000;i++){const o={};for(let k=0;k<72;k++)o['p'+i%7+'_'+k]=k;if(i%2)kept.push(o)}
 if(kept.length>30000)kept=[];const f=document.createElement('iframe');document.body.append(f);f.remove();
 d.textContent=++n;if(n<20)setTimeout(grow,0);else report('grow',{rounds:n})})()</script>"""),
    "/download.html": ("Download", "rgb(60,60,120)", "<a class=big href=/file.bin>Download</a>"),
    "/opener.html": ("Opener", "rgb(140,40,40)", """<div class=big id=d>Sign in</div><script>
d.onclick=()=>{window.open('/popup.html','signin','width=400,height=500')};
onmessage=e=>{report('opener',{got:e.data});document.body.style.background='rgb(30,160,90)'}</script>"""),
    "/popup.html": ("Sign in", "rgb(40,80,200)", """<div class=big id=d>Allow</div><script>
report('popup',{opener:!!window.opener});
setTimeout(()=>report('newtab',{width:innerWidth,dpr:devicePixelRatio}),1500);
d.onclick=()=>{if(window.opener)window.opener.postMessage('signed-in',location.origin);window.close()}</script>"""),
    "/full.html": ("Full screen", "rgb(60,60,60)", """<div class=big id=d style='background:rgb(200,40,200)'>Full screen</div><script>
let n=innerHeight;d.onclick=()=>d.requestFullscreen().catch(e=>report('full',{error:e.message}));
onresize=()=>{};document.onfullscreenchange=()=>setTimeout(()=>report('full',{on:!!document.fullscreenElement,before:n,height:innerHeight}),1200)
</script>"""),
    "/media.html": ("Media", "rgb(20,20,20)", """<div id=box></div><div class=big id=d>Play</div><script>
const src=new URLSearchParams(location.search).get('src'),video=/webm|mp4/.test(src);
const m=document.createElement(video?'video':'audio');m.src='/media/'+src;m.controls=true;m.style.width='100%';if(video)m.style.height='300px';m.playsInline=true;box.append(m);
m.onerror=()=>report('media',{src,error:m.error.code+' '+m.error.message});
d.onclick=async()=>{try{await m.play()}catch(e){report('media',{src,error:''+e});return}
 const c=document.createElement('canvas');c.width=c.height=64;let lit=0;
 const t0=performance.now();setTimeout(()=>{if(video){const g=c.getContext('2d');g.drawImage(m,0,0,64,64);
  lit=g.getImageData(0,0,64,64).data.reduce((a,b,i)=>i%4==3?a:Math.max(a,b),0)}
  const q=m.getVideoPlaybackQuality?m.getVideoPlaybackQuality():{};
  report('media',{src,at:m.currentTime.toFixed(2),after:((performance.now()-t0)/1000).toFixed(2),w:m.videoWidth||0,lit,
   frames:q.totalVideoFrames||0,dropped:q.droppedVideoFrames||0,length:m.duration})},5000)}</script>"""),
}


class Site(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    hits, agents, cookies, reports = [], {}, {}, {}

    def log_message(self, *args):
        pass

    def reply(self, body, ctype="text/html", extra=(), status=200):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in extra:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def websocket(self):
        """The opening handshake, then one text message sent back."""
        key = self.headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", base64.b64encode(hashlib.sha1(key.encode()).digest()).decode())
        self.end_headers()
        b = self.rfile.read(2)
        n, mask = b[1] & 127, self.rfile.read(4)
        text = bytes(c ^ mask[i % 4] for i, c in enumerate(self.rfile.read(n)))
        out = b"pong:" + text
        self.wfile.write(struct.pack("BB", 0x81, len(out)) + out)
        self.wfile.flush()
        self.rfile.read(1)
        self.close_connection = True

    def media(self, name):
        path = os.path.join(MEDIA, os.path.basename(name))
        if not os.path.isfile(path):
            return self.send_error(404)
        with open(path, "rb") as f:
            data = f.read()
        ctype = TYPES.get(os.path.splitext(path)[1], "application/octet-stream")
        m = re.match(r"bytes=(\d+)-(\d*)$", self.headers.get("Range", ""))
        if not m:
            return self.reply(data, ctype, [("Accept-Ranges", "bytes")])
        a = int(m.group(1))
        b = min(int(m.group(2) or len(data) - 1), len(data) - 1)
        self.reply(data[a:b + 1], ctype, [("Accept-Ranges", "bytes"),
                                          ("Content-Range", "bytes %d-%d/%d" % (a, b, len(data)))], 206)

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        path = url.path
        self.hits.append(self.path)
        self.agents[path] = self.headers.get("User-Agent", "")
        self.cookies[path] = self.headers.get("Cookie", "")
        if self.extra(path):
            return
        if path == "/report":
            q = dict(urllib.parse.parse_qsl(url.query))
            self.reports.setdefault(q.pop("name", ""), []).append(q)
            self.reply(b"ok", "text/plain")
        elif path == "/ws" and self.headers.get("Upgrade", "").lower() == "websocket":
            self.websocket()
        elif path == "/login":
            self.reply((HEAD % ("Signed in", "rgb(30,160,90)") + "<div class=big>Signed in</div>").encode(), extra=[
                ("Set-Cookie", "sid=s3ss10n; Path=/; HttpOnly; SameSite=Lax"),
                ("Set-Cookie", "keep=1; Path=/; Max-Age=864000")])
        elif path == "/file.bin":
            self.reply(FILE_BIN, "application/octet-stream", [("Content-Disposition", "attachment; filename=\"file.bin\"")])
        elif path.startswith("/media/"):
            self.media(path)
        elif path in PAGES:
            title, colour, body = PAGES[path]
            self.reply((HEAD % (title, colour) + body).encode())
        else:
            self.send_error(404)

    def extra(self, path):
        """For a subclass: serves path and returns True, or returns False."""
        return False


def serve(cls=Site):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), cls)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_address[1]
