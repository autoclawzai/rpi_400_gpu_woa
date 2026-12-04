# Phase 4A test: BO create/map from user mode, TFU on BO VAs, verify, free. Needs v3d >= 2.1.0.0 and Init done (run v3dctl.ps1 -Op Init first).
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
$W=64; $Hh=16; $n=$W*$Hh
$src=Bo ($n*4); $dst=Bo ($n*4*4)
"src h=$($src.H) va=0x{0:x} ptr=0x{1:x}" -f $src.Va,$src.Ptr.ToInt64()
"dst h=$($dst.H) va=0x{0:x} ptr=0x{1:x}" -f $dst.Va,$dst.Ptr.ToInt64()
for($i=0;$i -lt $n;$i++){ [Runtime.InteropServices.Marshal]::WriteInt32($src.Ptr,$i*4,0x3f800000+$i) }
for($i=0;$i -lt $n*4;$i++){ [Runtime.InteropServices.Marshal]::WriteInt32($dst.Ptr,$i*4,0x11111111) }
$o=[V3DX]::Io(0x813,(Bytes @($src.Va,$dst.Va,$W,$Hh,200)),20)
"tfu status=0x{0:x} cvtct {1}->{2} hubSts=0x{3:x} usec={4}" -f (U32 $o 0),(U32 $o 4),(U32 $o 8),(U32 $o 12),(U32 $o 16)
$bad=0; $wt=$W/4
for($y=0;$y -lt $Hh;$y++){ for($x=0;$x -lt $W;$x++){
  $off = 64*(([math]::Floor($y/4))*$wt + [math]::Floor($x/4)) + ($x -band 3)*4 + ($y -band 3)*16
  $v=[Runtime.InteropServices.Marshal]::ReadInt32($dst.Ptr,[int]$off); if(($v -band 0xffffffff) -ne (0x3f800000+$y*$W+$x)){$bad++} } }
"mismatches=$bad/$n"
# where did each source element land? (dword index in dst)
$pos=@{}; for($d=0;$d -lt $n*4;$d++){ $v=[Runtime.InteropServices.Marshal]::ReadInt32($dst.Ptr,$d*4); if($v -ne 0x11111111){ $pos[$v - 0x3f800000]=$d } }
"written dwords=$($pos.Count) (expected $n)"
"landing of src idx 0..19: " + ((0..19 | % { "$_>" + $pos[$_] }) -join ' ')
"landing of src idx 64..67: " + ((64..67 | % { "$_>" + $pos[$_] }) -join ' ')
"landing of src idx 256..259: " + ((256..259 | % { "$_>" + $pos[$_] }) -join ' ')
"max written dword=" + (($pos.Values | Measure -Maximum).Maximum)
foreach($b in @($src,$dst)){ $f=[V3DX]::Io(0x812,(Bytes @($b.H)),4); "free h=$($b.H) status=0x{0:x}" -f (U32 $f 0) }
