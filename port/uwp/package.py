#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""OpenTricky for Xbox One (developer mode): lays the app out and packs it.

  python port/uwp/package.py --game <ssx_tricky.dll> --shell <OpenTricky.exe>
                             --out <folder> [--llvm-mingw <dir>] [--pack]

<out>/layout is the app as loose files (AppxManifest.xml, the two binaries,
Assets/): `Add-AppxPackage -Register <out>\\layout\\AppxManifest.xml` runs it on
a PC in developer mode. --pack also makes <out>/OpenTricky-<version>-xbox.msix
(makeappx) and signs it with a self-signed certificate made for the purpose
(signtool; the console's Device Portal takes any signed package).

No disc image, music or video goes in: the game reads the player's own image
from the app's LocalState folder.
"""
import argparse, glob, os, re, shutil, subprocess, sys
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
IDENTITY = "OpenTricky.Xbox"
PUBLISHER = "CN=OpenTricky-Dev"

MANIFEST = """<?xml version="1.0" encoding="utf-8"?>
<Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
         xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10"
         IgnorableNamespaces="uap">
  <Identity Name="{identity}" Publisher="{publisher}" Version="{version}" ProcessorArchitecture="x64" />
  <Properties>
    <DisplayName>OpenTricky</DisplayName>
    <PublisherDisplayName>OpenTricky (unofficial fan project)</PublisherDisplayName>
    <Logo>Assets\\StoreLogo.png</Logo>
  </Properties>
  <Dependencies>
    <TargetDeviceFamily Name="Windows.Universal" MinVersion="10.0.17763.0" MaxVersionTested="10.0.19041.0" />
  </Dependencies>
  <Resources>
    <Resource Language="en-us" />
  </Resources>
  <Applications>
    <Application Id="App" Executable="OpenTricky.exe" EntryPoint="OpenTricky.App">
      <uap:VisualElements DisplayName="OpenTricky" Description="OpenTricky"
                          Square150x150Logo="Assets\\Square150x150Logo.png"
                          Square44x44Logo="Assets\\Square44x44Logo.png"
                          BackgroundColor="#0b1a33">
        <uap:DefaultTile Wide310x150Logo="Assets\\Wide310x150Logo.png" />
        <uap:SplashScreen Image="Assets\\SplashScreen.png" BackgroundColor="#0b1a33" />
      </uap:VisualElements>
    </Application>
  </Applications>
</Package>
"""


def version():
    text = open(os.path.join(HERE, "..", "src", "version.h"), encoding="utf-8").read()
    n = [int(re.search(r"#define\s+OT_VERSION_%s\s+(\d+)" % k, text).group(1)) for k in ("MAJOR", "MINOR", "PATCH")]
    return "%d.%d.%d.0" % tuple(n)


def assets(dst):
    """The tiles, from the fork's own icon (port/src/ssx_recomp.ico)."""
    os.makedirs(dst, exist_ok=True)
    ico = Image.open(os.path.join(HERE, "..", "src", "ssx_recomp.ico"))
    ico.size = max(ico.info.get("sizes", {ico.size}))
    icon = ico.convert("RGBA")
    for name, (w, h) in {"StoreLogo.png": (50, 50), "Square44x44Logo.png": (44, 44),
                         "Square150x150Logo.png": (150, 150), "Wide310x150Logo.png": (310, 150),
                         "SplashScreen.png": (620, 300)}.items():
        canvas = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        side = int(min(w, h) * (0.9 if w == h else 0.8))
        small = icon.resize((side, side), Image.LANCZOS)
        canvas.paste(small, ((w - side) // 2, (h - side) // 2), small)
        canvas.save(os.path.join(dst, name))


def sdk_tool(name):
    hits = sorted(glob.glob(os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
                                         "Windows Kits", "10", "bin", "10.*", "x64", name)))
    if not hits:
        sys.exit("package.py: %s not found (Windows 10 SDK)" % name)
    return hits[-1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", required=True)
    ap.add_argument("--shell", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--llvm-mingw", default=os.environ.get("LLVM_MINGW", ""))
    ap.add_argument("--pack", action="store_true")
    ap.add_argument("--disc", help="put this disc image inside the package (your own console only: "
                                   "such a package holds the game and must never be shared)")
    ap.add_argument("--revision", type=int, default=0, help="fourth number of the package version")
    a = ap.parse_args()

    layout = os.path.join(a.out, "layout")
    if os.path.isdir(layout):
        shutil.rmtree(layout)
    os.makedirs(layout)
    shutil.copy2(a.shell, os.path.join(layout, "OpenTricky.exe"))
    game = os.path.join(layout, "ssx_tricky.dll")
    strip = os.path.join(a.llvm_mingw, "bin", "llvm-strip.exe")
    if a.llvm_mingw and os.path.isfile(strip):
        # the debug information stays with the build (crash addresses): --only-keep-debug there
        subprocess.check_call([strip, "--strip-debug", "-o", game, a.game])
    else:
        shutil.copy2(a.game, game)
    assets(os.path.join(layout, "Assets"))
    ver = version()
    if a.revision:
        ver = ver.rsplit(".", 1)[0] + ".%d" % a.revision
    # The folder always exists: on a console with little app-data storage the image is
    # uploaded into it after the install (Device Portal, DevelopmentFiles\WindowsApps\<package>\disc).
    os.makedirs(os.path.join(layout, "disc"))
    with open(os.path.join(layout, "disc", "README.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("Put the disc image of your own SSX Tricky (Xbox, USA) here, as an .iso file.\n")
    if a.disc:
        shutil.copy2(a.disc, os.path.join(layout, "disc", "SSX Tricky.iso"))
    with open(os.path.join(layout, "AppxManifest.xml"), "w", encoding="utf-8", newline="\n") as f:
        f.write(MANIFEST.format(identity=IDENTITY, publisher=PUBLISHER, version=ver))
    lic = os.path.join(HERE, "..", "..", "LICENSE")
    if os.path.isfile(lic):
        shutil.copy2(lic, os.path.join(layout, "LICENSE.txt"))
    print("layout:", layout)
    for n in sorted(os.listdir(layout)):
        p = os.path.join(layout, n)
        print("   %-22s %s" % (n, "%d bytes" % os.path.getsize(p) if os.path.isfile(p) else "<dir>"))

    if a.pack:
        msix = os.path.join(a.out, "OpenTricky-%s-xbox%s.msix" % (ver.rsplit(".", 1)[0],
                                                                 "-with-disc-DO-NOT-SHARE" if a.disc else ""))
        if os.path.exists(msix):
            os.remove(msix)
        subprocess.check_call([sdk_tool("makeappx.exe"), "pack", "/o"] + (["/nc"] if a.disc else []) + ["/d", layout, "/p", msix],
                              stdout=subprocess.DEVNULL)
        pfx = os.path.join(a.out, "OpenTricky-Dev.pfx")
        if not os.path.isfile(pfx):
            ps = ("$c = New-SelfSignedCertificate -Type Custom -Subject '%s' -KeyUsage DigitalSignature "
                  "-FriendlyName 'OpenTricky dev package' -CertStoreLocation 'Cert:\\CurrentUser\\My' "
                  "-TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3','2.5.29.19={text}'); "
                  "$p = ConvertTo-SecureString -String 'opentricky' -Force -AsPlainText; "
                  "Export-PfxCertificate -Cert $c -FilePath '%s' -Password $p | Out-Null; "
                  "Remove-Item ('Cert:\\CurrentUser\\My\\' + $c.Thumbprint)") % (PUBLISHER, pfx)
            subprocess.check_call(["powershell", "-NoProfile", "-Command", ps])
        subprocess.check_call([sdk_tool("signtool.exe"), "sign", "/fd", "SHA256", "/f", pfx, "/p", "opentricky", msix],
                              stdout=subprocess.DEVNULL)
        print("package:", msix, "(%d MB)" % (os.path.getsize(msix) // (1 << 20)))


if __name__ == "__main__":
    main()
