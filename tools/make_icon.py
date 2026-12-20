import cairocffi as cairo, math, struct, io
from PIL import Image
def rr(c, x, y, w, h, r):
    c.new_sub_path()
    c.arc(x+w-r, y+r, r, -math.pi/2, 0); c.arc(x+w-r, y+h-r, r, 0, math.pi/2)
    c.arc(x+r, y+h-r, r, math.pi/2, math.pi); c.arc(x+r, y+r, r, math.pi, 1.5*math.pi); c.close_path()
def draw(n):
    s = cairo.ImageSurface(cairo.FORMAT_ARGB32, n, n); c = cairo.Context(s); c.scale(n/256, n/256)
    small = n <= 24
    # tile
    rr(c, 8, 8, 240, 240, 58)
    g = cairo.LinearGradient(0, 8, 0, 248); g.add_color_stop_rgb(0, 0x86/255, 0x9C/255, 1.0); g.add_color_stop_rgb(1, 0x55/255, 0x63/255, 0xEE/255)
    c.set_source(g); c.fill()
    # soft top highlight
    rr(c, 8, 8, 240, 240, 58); c.clip()
    h = cairo.RadialGradient(90, 30, 10, 90, 30, 220); h.add_color_stop_rgba(0, 1, 1, 1, .22); h.add_color_stop_rgba(1, 1, 1, 1, 0)
    c.set_source(h); c.paint(); c.reset_clip()
    c.set_source_rgb(1, 1, 1); c.set_line_cap(cairo.LINE_CAP_ROUND); c.set_line_join(cairo.LINE_JOIN_ROUND)
    lw = 26 if small else 18
    # monitor
    c.set_line_width(lw); rr(c, 52, 62, 152, 104, 16); c.stroke()
    # stand
    c.move_to(128, 166 + lw/2); c.line_to(128, 198); c.stroke()
    c.move_to(92, 200); c.line_to(164, 200); c.stroke()
    # play triangle
    c.move_to(112, 90); c.line_to(152, 114); c.line_to(112, 138); c.close_path()
    c.set_line_width(8); c.stroke_preserve(); c.fill()
    buf = io.BytesIO(); s.write_to_png(buf); return buf.getvalue()
sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
pngs = [draw(n) for n in sizes]
# .ico with PNG-compressed entries (supported since Vista)
out = struct.pack('<HHH', 0, 1, len(sizes)); off = 6 + 16*len(sizes)
for n, p in zip(sizes, pngs):
    out += struct.pack('<BBBBHHII', n % 256, n % 256, 0, 0, 1, 32, len(p), off); off += len(p)
open('luniremotedesk.ico', 'wb').write(out + b''.join(pngs))
open('icon256.png', 'wb').write(pngs[-1])
# contact sheet at real sizes
sheet = Image.new('RGB', (620, 280), (236, 238, 242)); x = 10
for n, p in zip(sizes[::-1], pngs[::-1]):
    im = Image.open(io.BytesIO(p)); 
    if n == 128: x = 280; 
    sheet.paste(im, (x, 10 if n >= 128 else 160), im); x += n + 12 if n < 128 else 0
    if n == 128: x = 280
sheet.save('sheet.png')
