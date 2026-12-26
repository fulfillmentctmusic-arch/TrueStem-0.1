import socket, sys, struct
import numpy as np, torch, julius
from demucs.pretrained import get_model
from demucs.apply import apply_model

HOP, LOOK, CTX, FADE = 0.5, 0.25, 4.0, 0.02   # seconds

def recv(c, n):
    b = bytearray()
    while len(b) < n:
        d = c.recv(n - len(b))
        if not d: sys.exit(0)
        b += d
    return bytes(b)

srv = socket.socket(); srv.bind(("127.0.0.1", int(sys.argv[1]))); srv.listen(1); srv.settimeout(300)
dev = "cuda" if torch.cuda.is_available() else "cpu"
model = get_model("htdemucs_6s").to(dev).eval()
c, _ = srv.accept(); c.settimeout(None)
sr = struct.unpack("<i", recv(c, 4))[0]
hop, look, fade = int(sr * HOP), int(sr * LOOK), int(sr * FADE)
ctx = torch.zeros(2, int(sr * CTX))
# model order: drums, bass, other, vocals, guitar, piano -> plugin: vocals, drums, bass, guitar, piano, other
order = [3, 0, 1, 4, 5, 2]
prev = None
ramp = torch.linspace(0, 1, fade)
c.sendall(b"OK")
while True:
    x = np.frombuffer(recv(c, hop * 8), "<f4").reshape(hop, 2).T.copy()
    ctx = torch.cat([ctx[:, hop:], torch.from_numpy(x)], 1)
    w = julius.resample_frac(ctx.to(dev), sr, model.samplerate)
    ref = w.mean(0); m, s = ref.mean(), ref.std() + 1e-5
    with torch.no_grad():
        y = apply_model(model, ((w - m) / s)[None], device=dev, shifts=0, split=False)[0] * s + m
    y = julius.resample_frac(y, model.samplerate, sr, output_length=ctx.shape[1]).cpu()[order]
    end = ctx.shape[1] - look
    dry = ctx[:, end - hop:end]
    out = y[:, :, end - hop:end].clone()
    if prev is not None:
        out[:, :, :fade] = prev * (1 - ramp) + out[:, :, :fade] * ramp
    prev = y[:, :, end:end + fade].clone()
    out[5] = dry - out[:5].sum(0)              # Other = ส่วนที่เหลือทั้งหมด
    c.sendall(out.permute(2, 0, 1).contiguous().numpy().astype("<f4").tobytes())  # [frame][stem][ch]
