# Phase 4B: run a hand-assembled QPU compute shader (1 workgroup) that writes a constant to a BO via the TMU. Needs v3d >= 2.2.0.0 and Init done.
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class V3DX {
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint cd, uint fl, IntPtr t);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] i, uint il, byte[] o, uint ol, out uint ret, IntPtr ov);
  public static SafeFileHandle H;
  public static void Open() { H = CreateFile("\\\\.\\V3DGpu", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); if (H.IsInvalid) throw new Exception("open err " + Marshal.GetLastWin32Error()); }
  public static byte[] Io(uint fn, byte[] i, int outLen) {
    var o = new byte[outLen]; uint r; uint code = (0x8000u << 16) | (fn << 2);
    if (!DeviceIoControl(H, code, i, (uint)i.Length, o, (uint)outLen, out r, IntPtr.Zero)) throw new Exception("ioctl err " + Marshal.GetLastWin32Error());
    return o;
  }
}
'@
function U32($b,$o){ [BitConverter]::ToUInt32($b,$o) }
function Bytes([uint32[]]$a){ $r=New-Object byte[] ($a.Length*4); [Buffer]::BlockCopy($a,0,$r,0,$r.Length); ,$r }
[V3DX]::Open()
function Bo($size){ $o=[V3DX]::Io(0x810,(Bytes @($size)),16); if((U32 $o 0) -ne 0){throw ("BO_CREATE status 0x{0:x}" -f (U32 $o 0))}; $h=U32 $o 4; $va=U32 $o 8
  $m=[V3DX]::Io(0x811,(Bytes @($h)),12); if((U32 $m 0) -ne 0){throw ("BO_MAP status 0x{0:x}" -f (U32 $m 0))}
  [pscustomobject]@{H=$h;Va=$va;Ptr=[IntPtr][BitConverter]::ToInt64($m,4)} }
$M=[Runtime.InteropServices.Marshal]
$sh=Bo 4096; $un=Bo 4096; $dst=Bo 4096
# QPU (V3D 4.2) program from Mesa qpu_pack: ldunif; or rf0,r5,r5 + ldunif; or tmud,r5,r5; or tmua,rf0,rf0; tmuwt; thrsw; nop; nop
$code=@(0x3c403186bb800000,0x3c402180b682d000,0x3c00318bb682d000,0x3c00318cb6836000,0x3c003186bb815000,0x3c203186bb800000,0x3c003186bb800000,0x3c003186bb800000)
for($i=0;$i -lt 4096/4;$i++){ $M::WriteInt32($sh.Ptr,$i*4,0); $M::WriteInt32($dst.Ptr,$i*4,0x11111111) }
$k=0; foreach($w in $code){ $M::WriteInt32($sh.Ptr,$k,[int]($w -band 0xffffffff)); $M::WriteInt32($sh.Ptr,$k+4,[int](($w -shr 32) -band 0xffffffff)); $k+=8 }
$val=0x1CAFE00D
$M::WriteInt32($un.Ptr,0,[int]$dst.Va); $M::WriteInt32($un.Ptr,4,[int]$val)
"shader va=0x{0:x} uniforms va=0x{1:x} dst va=0x{2:x}" -f $sh.Va,$un.Va,$dst.Va
# cfg: 1x1x1 workgroups, wg_size 1, 1 wg/supergroup, 1 batch, pnan|single_seg
[uint32[]]$cfg=@((1 -shl 16),(1 -shl 16),(1 -shl 16),0x101,0,($sh.Va -bor 3),$un.Va)
$o=[V3DX]::Io(0x814,(Bytes @($cfg+@(500))),20)
"csd status=0x{0:x} csd_status {1:x}->{2:x} core_int=0x{3:x} usec={4}" -f (U32 $o 0),(U32 $o 4),(U32 $o 8),(U32 $o 12),(U32 $o 16)
$r=$M::ReadInt32($dst.Ptr,0); "dst[0]=0x{0:x} expected 0x{1:x} -> {2}" -f $r,$val,$(if($r -eq $val){'PASS'}else{'FAIL'})
"dst[1]=0x{0:x} (untouched 0x11111111)" -f $M::ReadInt32($dst.Ptr,4)
foreach($b in @($sh,$un,$dst)){ $f=[V3DX]::Io(0x812,(Bytes @($b.H)),4) }
