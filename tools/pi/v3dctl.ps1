# Usage: v3dctl.ps1 -Op Init|Selftest|Fault|Reset|Fini|Status   (or -Seq "Init,Selftest,Reset,Selftest,Fini")
param([string]$Op = 'Status', [string]$Seq = '', [uint32]$Arg = 0)
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text; using Microsoft.Win32.SafeHandles;
public static class V3D {
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint cd, uint fl, IntPtr t);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern bool DeviceIoControl(SafeFileHandle h, uint code, ref uint i, uint il, byte[] o, uint ol, out uint ret, IntPtr ov);
  public static string Ioctl(uint fn, uint arg) {
    var h = CreateFile("\\\\.\\V3DGpu", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
    if (h.IsInvalid) return "open failed err=" + Marshal.GetLastWin32Error();
    var buf = new byte[8192]; uint ret;
    uint code = (0x8000u << 16) | (0u << 14) | (fn << 2) | 0u;
    bool ok = DeviceIoControl(h, code, ref arg, 4, buf, (uint)buf.Length, out ret, IntPtr.Zero);
    h.Close();
    return ok ? Encoding.Unicode.GetString(buf, 0, (int)ret).TrimEnd('\0') : "ioctl failed err=" + Marshal.GetLastWin32Error();
  }
}
'@
$map = @{ Init=0x800; Selftest=0x801; Reset=0x802; Fini=0x803; Status=0x804; Fault=0x805; TryIrq=0x806 }
$ops = if ($Seq) { $Seq -split ',' } else { @($Op) }
foreach ($o in $ops) { "[$o] " + [V3D]::Ioctl([uint32]$map[$o], $Arg) }
