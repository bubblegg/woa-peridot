"""Poco F6, sda: makes room for Windows in a COPY of the partition table. Touches files only.
usage: make_gpt.py <backup folder> <output folder> [<GB for Windows>]
Without a size Android goes: its data partition (userdata, the last one) is replaced by esp + win.
With a size Android stays: userdata gets smaller, win comes behind it. The table has only one free entry, so rawdump (300 MB, only used for memory dumps
after a crash) becomes the start partition.
Writes the four changed pieces (one 4096-byte sector each) plus plan.txt with where each belongs,
and esp.bin + esp.txt: the start partition, formatted and empty."""
import hashlib, os, struct, sys, uuid, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); sys.dont_write_bytecode = True
import fat32

S = 4096
ESP_LBAS = (1 << 30) // S
src, out = sys.argv[1:3]; GB = int(sys.argv[3]) if len(sys.argv) > 3 else 0; MIN_WIN, MIN_ANDROID = 64, 24
head = open(os.path.join(src, 'gpt_sda_first1M.img'), 'rb').read()
tail = open(os.path.join(src, 'gpt_sda_last1M.img'), 'rb').read()
DISK = (struct.unpack_from('<Q', head, S + 32)[0] + 1) * S      # the first table names the last sector of the storage
last = DISK // S - 1
tail0 = (DISK - len(tail)) // S                       # LBA of the first sector in the tail file
sec = lambda lba: head[lba * S:(lba + 1) * S] if lba * S < len(head) else tail[(lba - tail0) * S:(lba - tail0 + 1) * S]
need = lambda ok, msg: ok or sys.exit('STOP: ' + msg)


def parse(hdr, table_of):
    need(hdr[:8] == b'EFI PART', 'no GPT header')
    hs, crc = struct.unpack_from('<II', hdr, 12)
    need(zlib.crc32(hdr[:16] + bytes(4) + hdr[20:hs]) == crc, 'header checksum')
    my, alt, first, lst = struct.unpack_from('<4Q', hdr, 24)
    tl, n, z, tc = struct.unpack_from('<QIII', hdr, 72)
    need(n == 32 and z == 128, 'unexpected table size')
    t = table_of(tl)
    need(zlib.crc32(t[:n * z]) == tc, 'table checksum')
    return dict(my=my, alt=alt, first=first, last=lst, tl=tl, hs=hs), t


def entries(t):
    r = []
    for i in range(32):
        e = t[i * 128:i * 128 + 128]
        if any(e[:16]):
            a, b = struct.unpack_from('<QQ', e, 32)
            r.append((i + 1, e[56:].decode('utf-16le').rstrip('\0'), a, b))
    return r


p, pt = parse(sec(1), sec)
b, bt = parse(sec(last), sec)
need(p['my'] == 1 and p['alt'] == last and b['my'] == last and b['alt'] == 1, 'header positions')
need(pt == bt, 'the two tables differ')
old = entries(pt)
need(len(old) == 31 and [e[0] for e in old] == list(range(1, 32)) and old[30][1] == 'userdata', f'not the partition table of a stock Poco F6 (31 entries, userdata last): {len(old)} entries, last {old[-1][1]}')
need('win' not in [e[1] for e in old], 'there is a Windows partition already'); OLD = old[30][1:]
need(max(e[3] for e in old[:30]) < OLD[1], 'something else lies behind userdata')
need(OLD[1] % 256 == 0, 'start not aligned')

end = (p['last'] + 1) // 256 * 256 - 1
if GB:
    raw = [e for e in old if e[1] == 'rawdump']
    need(len(raw) == 1 and raw[0][3] - raw[0][2] + 1 == 76800, 'rawdump has not the expected 300 MB')
    raw = raw[0]; esp = raw[2:]; win = (end + 1 - (GB << 30) // S, end); data = (OLD[1], win[0] - 1)
    need((data[1] - data[0] + 1) * S >= MIN_ANDROID << 30, f'less than {MIN_ANDROID} GB would be left for Android')
else:
    raw = data = None; esp = (OLD[1], OLD[1] + ESP_LBAS - 1); win = (esp[1] + 1, end)
need(esp[0] >= p['first'] and win[1] <= p['last'] and win[0] % 256 == 0, 'new limits')
need((win[1] - win[0] + 1) * S >= MIN_WIN << 30, f'less than {MIN_WIN} GB would be left for Windows')


def entry(kind, a, z, name):
    return (uuid.UUID(kind).bytes_le + uuid.uuid4().bytes_le + struct.pack('<QQQ', a, z, 0) + name.encode('utf-16le').ljust(72, b'\0'))


t = bytearray(pt)
slot = raw[0] - 1 if GB else 30
t[slot * 128:(slot + 1) * 128] = entry('c12a7328-f81f-11d2-ba4b-00a0c93ec93b', *esp, 'esp')
if GB: struct.pack_into('<Q', t, 30 * 128 + 40, data[1])
t[31 * 128:32 * 128] = entry('ebd0a0a2-b9e5-4433-87c0-68b6b72699c7', *win, 'win')
t = bytes(t)
for i in range(30): need(i == slot or t[i * 128:i * 128 + 128] == pt[i * 128:i * 128 + 128], 'another entry changed')


def header(h, hs):
    h = bytearray(h)
    struct.pack_into('<I', h, 88, zlib.crc32(t))
    struct.pack_into('<I', h, 16, 0)
    struct.pack_into('<I', h, 16, zlib.crc32(h[:hs]))
    return bytes(h)


new = [('backup_table', b['tl'], t, bt), ('backup_header', last, header(sec(last), b['hs']), sec(last)),
       ('primary_table', p['tl'], t, pt), ('primary_header', 1, header(sec(1), p['hs']), sec(1))]
os.makedirs(out, exist_ok=True); open(os.path.join(out, 'disk.txt'), 'w', newline='\n').write(f'{DISK}\n')
with open(os.path.join(out, 'plan.txt'), 'w', newline='\n') as f:
    for n, lba, d, o in new:
        need(len(d) == S and len(o) == S, 'sector size')
        open(os.path.join(out, n + '.bin'), 'wb').write(d)
        open(os.path.join(out, n + '.old.bin'), 'wb').write(o)
        f.write(f'{n} {lba} {hashlib.sha256(o).hexdigest()} {hashlib.sha256(d).hexdigest()}\n')

e = fat32.empty(esp[1] - esp[0] + 1, esp[0]); need(len(e) % S == 0 and len(e) < (esp[1] - esp[0] + 1) * S, 'start partition')
open(os.path.join(out, 'data.txt'), 'w', newline='\n').write(f'{data[0]}\n' if GB else '0\n')      # start of a data partition that needs formatting
open(os.path.join(out, 'esp.bin'), 'wb').write(e)
open(os.path.join(out, 'esp.txt'), 'w', newline='\n').write(f'{esp[0]} {len(e) // S} {hashlib.sha256(e).hexdigest()}\n')

# read the result back independently
got = {lba: open(os.path.join(out, n + '.bin'), 'rb').read() for n, lba, _, _ in new}
for lba in (1, last):
    h, tt = parse(got[lba], lambda l: got[l])
    r = entries(tt)
    same = lambda x: [e for e in x[:30] if e[0] != slot + 1]
    need(len(r) == 32 and same(r) == same(old), 'readback: old entries changed')
    need(r[slot][1:] == ('esp', *esp) and r[31][1:] == ('win', *win) and (not GB or r[30][1:] == ('userdata', *data)), 'readback: new entries')
    use = sorted((a, z) for _, _, a, z in r)
    need(all(x[1] < y[0] for x, y in zip(use, use[1:])), 'readback: overlap')
print('all other entries: unchanged')
print('Android stays, its data partition gets smaller' if GB else 'Android is removed')
for e in r:
    if e[0] > 30 or e[0] == slot + 1: print(f'new #{e[0]} {e[1]:8} LBA {e[2]}-{e[3]}  {(e[3] - e[2] + 1) * S / 2**30:.2f} GiB')
print(open(os.path.join(out, 'plan.txt')).read())
