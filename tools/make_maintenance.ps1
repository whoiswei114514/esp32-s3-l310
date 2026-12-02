param(
    [string]$PrinterName = 'L310 Template (FILE)',
    [string]$OutputPath = (Join-Path $PSScriptRoot '..\data\maintenance.prn'),
    [switch]$Force,
    [switch]$ValidateOnly
)
$ErrorActionPreference = 'Stop'

# 使用 Windows 原厂驱动渲染，禁止向真实 USB/TCP 端口的队列输出。
$source = @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class L310MaintenanceRenderer {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
    public struct DEVMODE {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string dmDeviceName;
        public ushort dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
        public uint dmFields;
        public short dmOrientation, dmPaperSize, dmPaperLength, dmPaperWidth;
        public short dmScale, dmCopies, dmDefaultSource, dmPrintQuality;
        public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string dmFormName;
        public ushort dmLogPixels;
        public uint dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
        public uint dmICMMethod, dmICMIntent, dmMediaType, dmDitherType;
        public uint dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight;
    }
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
    public struct DOCINFO {
        public int cbSize;
        [MarshalAs(UnmanagedType.LPWStr)] public string lpszDocName;
        [MarshalAs(UnmanagedType.LPWStr)] public string lpszOutput;
        [MarshalAs(UnmanagedType.LPWStr)] public string lpszDatatype;
        public uint fwType;
    }
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT {
        public int left, top, right, bottom;
        public RECT(int l, int t, int r, int b) { left=l; top=t; right=r; bottom=b; }
    }
    public class Result {
        public int JobId, DpiX, DpiY, WidthPixels, HeightPixels;
        public double WidthMm, HeightMm;
    }

    [DllImport("winspool.drv", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern bool OpenPrinter(string name, out IntPtr printer, IntPtr defaults);
    [DllImport("winspool.drv", SetLastError=true)] static extern bool ClosePrinter(IntPtr printer);
    [DllImport("winspool.drv", CharSet=CharSet.Unicode)]
    static extern int DocumentProperties(IntPtr window, IntPtr printer, string name, IntPtr output, IntPtr input, uint mode);
    [DllImport("gdi32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr CreateDC(string driver, string device, string output, IntPtr devmode);
    [DllImport("gdi32.dll")] static extern bool DeleteDC(IntPtr dc);
    [DllImport("gdi32.dll")] static extern int GetDeviceCaps(IntPtr dc, int index);
    [DllImport("gdi32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern int StartDoc(IntPtr dc, ref DOCINFO info);
    [DllImport("gdi32.dll")] static extern int StartPage(IntPtr dc);
    [DllImport("gdi32.dll")] static extern int EndPage(IntPtr dc);
    [DllImport("gdi32.dll")] static extern int EndDoc(IntPtr dc);
    [DllImport("gdi32.dll")] static extern int AbortDoc(IntPtr dc);
    [DllImport("gdi32.dll")] static extern int SetICMMode(IntPtr dc, int mode);
    [DllImport("gdi32.dll")] static extern IntPtr CreateSolidBrush(uint color);
    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr value);
    [DllImport("user32.dll")] static extern int FillRect(IntPtr dc, ref RECT rect, IntPtr brush);

    static int Dot(double mm, int dpi) { return (int)Math.Round(mm*dpi/25.4); }
    static void Draw(IntPtr dc, RECT rect, uint color) {
        IntPtr brush=CreateSolidBrush(color);
        if (brush==IntPtr.Zero) throw new Win32Exception();
        try { if (FillRect(dc,ref rect,brush)==0) throw new Win32Exception(); }
        finally { DeleteObject(brush); }
    }
    public static Result Render(string printerName, string outputPath) {
        IntPtr printer=IntPtr.Zero, mode=IntPtr.Zero, dc=IntPtr.Zero;
        bool document=false;
        try {
            if (!OpenPrinter(printerName,out printer,IntPtr.Zero)) throw new Win32Exception();
            int size=DocumentProperties(IntPtr.Zero,printer,printerName,IntPtr.Zero,IntPtr.Zero,0);
            if (size<Marshal.SizeOf(typeof(DEVMODE))) throw new Exception("Invalid driver DEVMODE.");
            mode=Marshal.AllocHGlobal(size);
            if (DocumentProperties(IntPtr.Zero,printer,printerName,mode,IntPtr.Zero,2)!=1)
                throw new Exception("Driver default settings failed.");
            DEVMODE settings=(DEVMODE)Marshal.PtrToStructure(mode,typeof(DEVMODE));
            settings.dmFields |= 0x1u | 0x2u | 0x10u | 0x800u;
            settings.dmOrientation=1;
            settings.dmPaperSize=9;
            settings.dmScale=100;
            settings.dmColor=2;
            settings.dmCopies=1;
            Marshal.StructureToPtr(settings,mode,false);
            // 保留驱动私有 DEVMODE 尾部，并请驱动验证公共字段。
            if (DocumentProperties(IntPtr.Zero,printer,printerName,mode,mode,10)!=1)
                throw new Exception("Driver settings validation failed.");
            dc=CreateDC("WINSPOOL",printerName,null,mode);
            if (dc==IntPtr.Zero) throw new Win32Exception();
            int dpiX=GetDeviceCaps(dc,88), dpiY=GetDeviceCaps(dc,90);
            if (dpiX<=0 || dpiY<=0) throw new Exception("Invalid printer resolution.");
            int offsetX=GetDeviceCaps(dc,112), offsetY=GetDeviceCaps(dc,113);
            int left=Dot(15,dpiX)-offsetX, middleX=Dot(20,dpiX)-offsetX, right=Dot(25,dpiX)-offsetX;
            int top=Dot(15,dpiY)-offsetY, middleY=Dot(20,dpiY)-offsetY, bottom=Dot(25,dpiY)-offsetY;
            if (left<0 || top<0 || right>GetDeviceCaps(dc,8) || bottom>GetDeviceCaps(dc,10))
                throw new Exception("Pattern would be outside the printable area.");
            DOCINFO info=new DOCINFO {
                cbSize=Marshal.SizeOf(typeof(DOCINFO)),
                lpszDocName="L310 10x10mm CMYK maintenance",
                lpszOutput=outputPath, lpszDatatype=null, fwType=0
            };
            int job=StartDoc(dc,ref info);
            if (job<=0) throw new Win32Exception();
            document=true;
            if (StartPage(dc)<=0) throw new Exception("StartPage failed.");
            SetICMMode(dc,1);
            // COLORREF 顺序为 00BBGGRR，四个目标色交给 Epson 驱动转换为墨滴。
            Draw(dc,new RECT(left,top,middleX,middleY),0x00ffff00u);
            Draw(dc,new RECT(middleX,top,right,middleY),0x00ff00ffu);
            Draw(dc,new RECT(left,middleY,middleX,bottom),0x0000ffffu);
            Draw(dc,new RECT(middleX,middleY,right,bottom),0x00000000u);
            if (EndPage(dc)<=0 || EndDoc(dc)<=0) throw new Exception("Driver rendering failed.");
            document=false;
            return new Result {
                JobId=job, DpiX=dpiX, DpiY=dpiY, WidthPixels=right-left, HeightPixels=bottom-top,
                WidthMm=(right-left)*25.4/dpiX, HeightMm=(bottom-top)*25.4/dpiY
            };
        } finally {
            if(document && dc!=IntPtr.Zero) AbortDoc(dc);
            if(dc!=IntPtr.Zero) DeleteDC(dc);
            if(mode!=IntPtr.Zero) Marshal.FreeHGlobal(mode);
            if(printer!=IntPtr.Zero) ClosePrinter(printer);
        }
    }
}
'@
if (-not ('L310MaintenanceRenderer' -as [type])) { Add-Type -TypeDefinition $source }
if ($ValidateOnly) {
    Write-Output 'Renderer compiled; no printer opened and no output created.'
    return
}
$printer = Get-Printer -Name $PrinterName -ErrorAction Stop
if ($printer.DriverName -ne 'EPSON L310 Series') { throw 'Select a queue using the EPSON L310 Series driver.' }
$filePort = $printer.PortName -eq 'FILE:' -or $printer.PortName -eq 'nul:' -or
    ([IO.Path]::IsPathRooted($printer.PortName) -and -not $printer.PortName.StartsWith('\\'))
if (-not $filePort) { throw 'Safety guard: queue must use FILE:, nul:, or an explicit local file path.' }
$OutputPath = [IO.Path]::GetFullPath($OutputPath)
if ($OutputPath.StartsWith('\\')) { throw 'Output must be a local file, not a UNC network path.' }
if ((Test-Path -LiteralPath $OutputPath) -and -not $Force) { throw "Output already exists: $OutputPath. Use -Force to overwrite." }
[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($OutputPath)) | Out-Null
$result = [L310MaintenanceRenderer]::Render($PrinterName, $OutputPath)
$deadline = [DateTime]::UtcNow.AddSeconds(30)
$oldSize = -1
$stable = 0
do {
    Start-Sleep -Milliseconds 250
    $file = Get-Item -LiteralPath $OutputPath -ErrorAction SilentlyContinue
    if ($file -and $file.Length -gt 0 -and $file.Length -eq $oldSize) { $stable++ } else { $stable = 0 }
    if ($file) { $oldSize = $file.Length }
    $jobs = @(Get-PrintJob -PrinterName $PrinterName -ErrorAction SilentlyContinue | Where-Object ID -eq $result.JobId)
} while (($stable -lt 4 -or $jobs.Count -gt 0) -and [DateTime]::UtcNow -lt $deadline)
if (-not $file -or $file.Length -eq 0 -or $file.Length -gt 2097152 -or $jobs.Count -gt 0) {
    throw 'Rendering did not produce a finished RAW file within 30 seconds.'
}
$metadata = [ordered]@{
    printer = $PrinterName
    driver = $printer.DriverName
    targetMm = @(10, 10)
    tileMm = @(5, 5)
    dpi = @($result.DpiX, $result.DpiY)
    rasterPixels = @($result.WidthPixels, $result.HeightPixels)
    actualMm = @($result.WidthMm, $result.HeightMm)
    bytes = $file.Length
    sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $OutputPath).Hash.ToLowerInvariant()
    created = [DateTimeOffset]::Now.ToString('o')
    colorNote = 'CMYK target colors are mapped to physical ink channels by the Epson driver.'
}
[IO.File]::WriteAllText("$OutputPath.json", ($metadata | ConvertTo-Json -Depth 4), [Text.UTF8Encoding]::new($false))
Write-Output ($metadata | ConvertTo-Json -Depth 4)
Write-Output "RAW template: $OutputPath"
