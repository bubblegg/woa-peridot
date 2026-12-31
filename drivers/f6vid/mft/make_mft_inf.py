r"""Prints the INF section [Vid_Mft]: registers the encoders of f6enc.dll (ARM64 and x64 programs) and f6encx86.dll (32-bit programs) with COM and Media Foundation, laid out as in Qualcomm's own INF.
No codec merit: it needs a certificate from Microsoft."""
import re, struct, sys, os, uuid
h = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'f6enc.h'), encoding='utf-8').read()
def clsid(n):
    v = [int(x, 16) for x in re.search(r'DEFINE_GUID\(' + n + r', ([^)]*)\)', h).group(1).split(',')]; return uuid.UUID(fields=(v[0], v[1], v[2], v[3], v[4], int.from_bytes(bytes(v[5:]), 'big')))
def text(n): return re.search(r'#define ' + n + r' L"([^"]*)"', h).group(1)
G = uuid.UUID; VIDEO = G('73646976-0000-0010-8000-00aa00389b71')
def fourcc(c): return G(bytes_le=c.encode() + VIDEO.bytes_le[4:])
def blob(items): # Media Foundation's form of a list of attributes ("AFMI")
    head, tail = b'AFMI' + struct.pack('<I', len(items)), b''; base = 8 + 32 * len(items)
    for k, v in items:
        if isinstance(v, int): head += G(k).bytes_le + struct.pack('<QQ', 0x13, v)
        else: s = v.encode('utf-16-le') + b'\0\0'; head += G(k).bytes_le + struct.pack('<QII', 0x1F, len(s), base + len(tail)); tail += s
    return head + tail
def hx(b): return ','.join('%02x' % x for x in b)
out = ['[Vid_Mft]']
for name, url, cls, code in (('F6ENC_NAME_H264', 'F6ENC_URL_H264', 'CLSID_F6EncH264', 'H264'), ('F6ENC_NAME_HEVC', 'F6ENC_URL_HEVC', 'CLSID_F6EncHevc', 'HEVC')):
    c = str(clsid(cls)); n = text(name); at = blob([('206b4fc8-fcf9-4c51-afe3-9764369e33a0', 1), ('2fb866ac-b078-4942-ab6c-003d05cda674', text(url)), ('3aecb0cc-035b-4bcc-8185-2b8d551ef3af', text('F6ENC_VENDOR')), ('53476a11-3f13-49fb-ac42-ee2733c96741', 1), ('f81a699a-649a-497d-8c73-29f8fed6ad7a', 1)])
    for wow, dll in (('', 'f6enc.dll'), ('Wow6432Node\\', 'f6encx86.dll')):
        k = 'HKLM, SOFTWARE\\Classes\\' + wow; t = k + 'MediaFoundation\\Transforms\\'
        out += [k + 'CLSID\\{%s},,, "%s"' % (c, n), k + 'CLSID\\{%s}\\InprocServer32,, 0x00020000, "%%13%%\\%s"' % (c, dll), k + 'CLSID\\{%s}\\InprocServer32, ThreadingModel,, "Both"' % c,
                t + c + ',,, "%s"' % n, t + c + ', InputTypes, 0x00000001, ' + hx(VIDEO.bytes_le + fourcc('NV12').bytes_le), t + c + ', OutputTypes, 0x00000001, ' + hx(VIDEO.bytes_le + fourcc(code).bytes_le),
                t + c + ', Attributes, 0x00000001, ' + hx(at), t + c + ', MFTFlags, 0x00010001, 4', t + 'Categories\\f79eac7d-e545-4387-bdee-d647d7bde42a\\' + c + ',,,']
print('\n'.join(out))
