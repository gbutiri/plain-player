# Packs the player for the Microsoft Store. The Store signs it, so it isn't signed here.
# python3 msix.py <app folder> <out.msix> <version a.b.c> <identity name> <publisher CN=...> <publisher display name>
# The last three are on the app's Product identity page in Partner Center and have to match it exactly.
import base64, hashlib, io, struct, sys, time, zlib
from pathlib import Path
from xml.sax.saxutils import escape, quoteattr
sys.path.insert(0, str(Path(__file__).parent))
from icon import icon

VIDEO = 'mp4 m4v mov mkv webm avi wmv mpg mpeg m2ts mts vob flv 3gp ogv'.split()
SONG = 'mp3 m4a aac flac wav ogg opus wma'.split()
app, out, version, name, publisher, shown = sys.argv[1:7]

def kinds(key, label, exts):
    types = ''.join(f'<uap:FileType>.{e}</uap:FileType>' for e in exts)
    return (f'<uap:Extension Category="windows.fileTypeAssociation"><uap:FileTypeAssociation Name="{key}">'
            f'<uap:DisplayName>{label}</uap:DisplayName><uap:Logo>Assets\\Tile44.png</uap:Logo>'
            f'<uap:SupportedFileTypes>{types}</uap:SupportedFileTypes></uap:FileTypeAssociation></uap:Extension>')

manifest = f'''<?xml version="1.0" encoding="utf-8"?>
<Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
  xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10"
  xmlns:rescap="http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities"
  IgnorableNamespaces="uap rescap">
  <Identity Name={quoteattr(name)} Publisher={quoteattr(publisher)} Version="{version}.0" ProcessorArchitecture="x64"/>
  <Properties>
    <DisplayName>Plain Player</DisplayName>
    <PublisherDisplayName>{escape(shown)}</PublisherDisplayName>
    <Description>Plays a video or a song. Nothing else.</Description>
    <Logo>Assets\\Store.png</Logo>
  </Properties>
  <Resources><Resource Language="en-us"/></Resources>
  <Dependencies>
    <TargetDeviceFamily Name="Windows.Desktop" MinVersion="10.0.17763.0" MaxVersionTested="10.0.26100.0"/>
  </Dependencies>
  <Capabilities><rescap:Capability Name="runFullTrust"/></Capabilities>
  <Applications>
    <Application Id="PlainPlayer" Executable="PlainPlayer.exe" EntryPoint="Windows.FullTrustApplication">
      <uap:VisualElements DisplayName="Plain Player" Description="Plays a video or a song. Nothing else."
        BackgroundColor="transparent" Square150x150Logo="Assets\\Tile150.png" Square44x44Logo="Assets\\Tile44.png"/>
      <Extensions>{kinds('video', 'Video', VIDEO)}{kinds('song', 'Song', SONG)}</Extensions>
    </Application>
  </Applications>
</Package>
'''

def png(n):
    b = io.BytesIO(); icon(n).save(b, 'PNG'); return b.getvalue()

EXE, PNG = 'application/x-msdownload', 'image/png'
files = [(f, (Path(app) / f).read_bytes(), EXE) for f in ('PlainPlayer.exe', 'libmpv-2.dll', 'd3dcompiler_43.dll')]
files += [('LICENSE.txt', (Path(__file__).parent / 'LICENSE.txt').read_bytes(), 'text/plain')]
files += [(f'Assets/{f}.png', png(n), PNG) for f, n in (('Tile44', 44), ('Store', 50), ('Tile150', 150))]
files += [('AppxManifest.xml', manifest.encode(), 'application/vnd.ms-appx.manifest+xml')]

# The zip is written by hand: the block map needs the packed size of every 64 KB block.
BLOCK = 65536
t = time.gmtime()
stamp = struct.pack('<HH', t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec // 2, (t.tm_year - 1980) << 9 | t.tm_mon << 5 | t.tm_mday)
body, heads, blocks = io.BytesIO(), [], []

def add(path, data, mapped=True):
    pack = not path.endswith('.png')
    n = path.encode()
    z = zlib.compressobj(9, zlib.DEFLATED, -15)
    parts, rows = [], []
    for i in range(0, len(data), BLOCK):
        b = data[i:i + BLOCK]
        c = z.compress(b) + z.flush(zlib.Z_FULL_FLUSH) if pack else b
        parts.append(c)
        size = f' Size="{len(c)}"' if pack else ''
        rows.append(f'<Block Hash="{base64.b64encode(hashlib.sha256(b).digest()).decode()}"{size}/>')
    if pack: parts.append(z.flush())
    packed = b''.join(parts)
    common = struct.pack('<HH', 0, 8 if pack else 0) + stamp + struct.pack('<IIIHH', zlib.crc32(data), len(packed), len(data), len(n), 0)
    heads.append(b'PK\1\2' + struct.pack('<HH', 45, 20) + common + struct.pack('<HHHII', 0, 0, 0, 0, body.tell()) + n)
    body.write(b'PK\3\4' + struct.pack('<H', 20) + common + n + packed)
    if mapped:
        blocks.append(f'<File Name="{path.replace("/", chr(92))}" Size="{len(data)}" LfhSize="{30 + len(n)}">{"".join(rows)}</File>')

for path, data, _ in files: add(path, data)
HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="no"?>\n'
add('AppxBlockMap.xml', (HEAD + '<BlockMap xmlns="http://schemas.microsoft.com/appx/2010/blockmap" HashMethod="http://www.w3.org/2001/04/xmlenc#sha256">'
    + ''.join(blocks) + '</BlockMap>').encode(), False)
types = {p.rsplit('.', 1)[1]: c for p, _, c in files}
add('[Content_Types].xml', (HEAD.replace('no', 'yes') + '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
    + ''.join(f'<Default Extension="{e}" ContentType="{c}"/>' for e, c in types.items())
    + '<Override PartName="/AppxBlockMap.xml" ContentType="application/vnd.ms-appx.blockmap+xml"/></Types>').encode(), False)

at, cd = body.tell(), b''.join(heads)
body.write(cd)
end = body.tell()
body.write(b'PK\6\6' + struct.pack('<QHHIIQQQQ', 44, 45, 45, 0, 0, len(heads), len(heads), len(cd), at))
body.write(b'PK\6\7' + struct.pack('<IQI', 0, end, 1))
body.write(b'PK\5\6' + struct.pack('<HHHHIIH', 0, 0, 65535, 65535, 0xFFFFFFFF, 0xFFFFFFFF, 0))
Path(out).write_bytes(body.getvalue())
print(out, len(body.getvalue()))
