# Unified GTA VI Launcher for larp + 2-Player Co-op (NVIDIA & AMD)
# - 1-click swap between Singleplayer (data\, mod dormant) and Online Co-op (data-coop\, F5 menu + Name HUD)
# - Self-downloads official larp from GitHub (NVIDIA or AMD) AND Co-op Mod from Google Drive automatically
# - Live 2-way integration with coop_mod.dll (real-time status, ping, invite copy/paste, live rename & controls)
# - Update check against the project's GitHub releases, with backup + roll back
# - Safe Start fail-safe (co-op profile with the mod switched off) and debug toggles
param(
    [string]$Root = (Split-Path -Parent $PSScriptRoot)
)
$ErrorActionPreference = 'Stop'
$Root = $Root.TrimEnd('\', '/')

[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$EXPECTED_SHA256 = 'B99F876B74D4A77F03AF5F878223B27BD647B5C35A79D5DECD9F716504239E93'

function Join-Multi([string[]]$Parts) {
    $p = $Parts[0]
    for ($i = 1; $i -lt $Parts.Length; $i++) {
        $p = Join-Path $p $Parts[$i]
    }
    $p
}

$binDir       = Join-Path $Root 'bin'
$modsDir      = Join-Path $Root 'mods'
$toolsDir     = Join-Path $Root 'tools'
$logsDir      = Join-Path $Root 'logs'
$optionsIni   = Join-Path $Root 'options.ini'
$coopIni      = Join-Path $modsDir 'coop.ini'
$sourceIni    = Join-Path $Root 'mod-source.ini'
$stateIni     = Join-Path $Root 'launcher-state.ini'
$gameDirFile  = Join-Path $Root 'game-dir.txt'
$statusJson   = Join-Path $logsDir 'coop-status.json'
$cmdFile      = Join-Path $logsDir 'coop-cmd.txt'
$launchErrFile = Join-Path $logsDir 'last-launch-error.txt'
$lastSessionIni = Join-Path $logsDir 'last-session.ini'
$updatesIni   = Join-Path $Root 'launcher-updates.ini'
$backupsDir   = Join-Path $Root 'backups'

# --- Update source (this project's GitHub releases) ---
# The newest release's larp-coop-mod-pack.zip (+ GTA6-Coop-Launcher.exe) is installed on request
# (or automatically if enabled); a backup is always made first and "Roll Back" restores it.
# Keep LAUNCHER_EDITION equal to the release tag this launcher is published in.
$LAUNCHER_EDITION = 'v4.3.2'
$BASE_RELEASE_TAG = 'v4.0.0'
$UPDATE_REPO      = 'marcuslennander-svg/larp-gta6-coop'
# LARP_COOP_UPDATE_API may point at another URL or a local JSON file (used for testing).
$updateApi = if ($env:LARP_COOP_UPDATE_API) { $env:LARP_COOP_UPDATE_API } else { "https://api.github.com/repos/$UPDATE_REPO/releases/latest" }
# Set by GTA6-Coop-Launcher.exe so an update can replace the exe that started us.
$launcherExe = $env:LARP_COOP_LAUNCHER_EXE

New-Item -ItemType Directory -Force $binDir, $modsDir, $logsDir | Out-Null

# --- Hardware detection ---
$card = try {
    Get-CimInstance Win32_VideoController | Where-Object { $_.Name -notmatch 'Basic|Virtual|Remote|Microsoft' } | Select-Object -First 1
} catch { $null }
$gpuName   = if ($card) { $card.Name } else { 'Unknown GPU' }
$gpuDriver = if ($card) { $card.DriverVersion } else { '' }
$isNvidia  = $gpuName -match 'NVIDIA|GeForce|RTX|GTX|Quadro'
$isAmd     = $gpuName -match 'AMD|Radeon'
$gpuVendor = if ($isNvidia) { 'NVIDIA' } elseif ($isAmd) { 'AMD' } else { 'Other' }

# --- Helpers ---
function Read-SimpleIni([string]$Path) {
    $map = @{}
    if (Test-Path -LiteralPath $Path) {
        foreach ($line in Get-Content -LiteralPath $Path) {
            $t = ($line -replace '[;#].*$', '').Trim()
            if (-not $t -or ($t.StartsWith('[') -and $t.EndsWith(']'))) { continue }
            $kv = $t -split '=', 2
            if ($kv.Count -eq 2) {
                $map[$kv[0].Trim().ToLowerInvariant()] = $kv[1].Trim()
            }
        }
    }
    $map
}

function Write-KeyValuesPreserving([string]$Path, [hashtable]$Values) {
    # Build the list by hand: casting Get-Content output gives a fixed-size list on PS 5.1,
    # and .Add() for a key that is not in the file yet would throw.
    $lines = [System.Collections.Generic.List[string]]::new()
    if (Test-Path -LiteralPath $Path) {
        foreach ($l in @(Get-Content -LiteralPath $Path)) { $lines.Add([string]$l) }
    }
    foreach ($k in $Values.Keys) {
        $set = "$k = $($Values[$k])"
        $at = -1
        for ($i = 0; $i -lt $lines.Count; $i++) {
            if ($lines[$i] -match "^\s*$([regex]::Escape($k))\s*=") { $at = $i; break }
        }
        if ($at -ge 0) { $lines[$at] = $set } else { $lines.Add($set) }
    }
    Set-Content -LiteralPath $Path -Value $lines -Encoding ASCII
}

function Sanitize-PlayerName([string]$Raw, [string]$Fallback = 'Player') {
    if (-not $Raw) { return $Fallback }
    $clean = ($Raw -replace '[;#=\|"\\/]', '') -replace '[\x00-\x1F\x7F]', ''
    $clean = ($clean -replace '\s+', ' ').Trim()
    if ($clean.Length -gt 24) { $clean = $clean.Substring(0, 24).Trim() }
    if (-not $clean) { return $Fallback }
    $clean
}

function Extract-DriveFileId([string]$InputText) {
    $s = $InputText.Trim()
    if (-not $s -or $s -match 'PASTE_GOOGLE_DRIVE') { return $null }
    if ($s -match '/file/d/([a-zA-Z0-9_-]{15,})') { return $Matches[1] }
    if ($s -match '[?&]id=([a-zA-Z0-9_-]{15,})') { return $Matches[1] }
    if ($s -match '^[a-zA-Z0-9_-]{15,}$') { return $s }
    $null
}

function Find-BotExe {
    $a = Join-Path $toolsDir 'coop-bot.exe'
    $b = Join-Path $Root 'coop-bot.exe'
    if (Test-Path -LiteralPath $a) { return $a }
    if (Test-Path -LiteralPath $b) { return $b }
    $null
}

function Get-LocalLanIp {
    try {
        $ip = [System.Net.Dns]::GetHostAddresses([System.Net.Dns]::GetHostName()) |
            Where-Object { $_.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork -and -not [System.Net.IPAddress]::IsLoopback($_) } |
            Select-Object -First 1
        if ($ip) { return $ip.IPAddressToString }
    } catch {}
    '127.0.0.1'
}

# --- Load current configs ---
$opt    = Read-SimpleIni $optionsIni
$coop   = Read-SimpleIni $coopIni
$srcCfg = Read-SimpleIni $sourceIni
$stCfg  = Read-SimpleIni $stateIni

function Get-Val([hashtable]$H, [string]$K, [string]$Def) {
    if ($H.ContainsKey($K) -and $H[$K]) { $H[$K] } else { $Def }
}

$defaultUser = Sanitize-PlayerName $env:USERNAME 'Player'
$initRole    = Get-Val $coop 'role' 'host'
$initName    = Sanitize-PlayerName (Get-Val $coop 'player_name' $(if ($initRole -eq 'join') { $defaultUser } else { 'Host' })) $defaultUser
$initAuto    = Get-Val $coop 'auto_connect' $(if ($initRole -eq 'host') { 'on' } else { 'on' })
$initHud     = Get-Val $coop 'show_hud_badge' 'on'
$updCfg      = Read-SimpleIni $updatesIni
$onValues    = @('on', 'true', '1', 'yes')

# --- Theme ---------------------------------------------------------------------------------
# Modern dark layout: sidebar navigation + pages of rounded cards, owner-drawn buttons,
# toggle switches and mode tiles. Every control keeps the variable name the logic below uses.
function New-Rgb([int]$r, [int]$g, [int]$b) { [System.Drawing.Color]::FromArgb($r, $g, $b) }
# Vice City night: deep purple, sunset pink -> orange, neon teal.
$colBg       = New-Rgb 18 10 32       # window / page background
$colSide     = New-Rgb 12 7 22        # sidebar
$colCard     = New-Rgb 30 19 50       # card surface
$colCardEdge = New-Rgb 56 36 88       # card outline
$colHeader   = New-Rgb 255 61 154     # accent (Vice pink)
$colAccent2  = New-Rgb 255 150 64     # accent (sunset orange)
$colCyan     = New-Rgb 46 226 214     # neon teal
$colGreen    = New-Rgb 52 222 140
$colAmber    = New-Rgb 255 190 80
$colRed      = New-Rgb 255 92 120
$colBtn      = New-Rgb 48 32 76
$colBtnLive  = New-Rgb 22 66 80
$colInput    = New-Rgb 17 10 30
$colInputEdge = New-Rgb 70 46 106
$colText     = New-Rgb 250 242 255
$colMuted    = New-Rgb 172 156 200
$colDisabled = New-Rgb 36 25 56

function New-UiFont([string[]]$Names, [float]$Size, [System.Drawing.FontStyle]$Style = [System.Drawing.FontStyle]::Regular) {
    $have = [System.Drawing.FontFamily]::Families | ForEach-Object { $_.Name }
    foreach ($n in $Names) { if ($have -contains $n) { return New-Object System.Drawing.Font($n, $Size, $Style) } }
    New-Object System.Drawing.Font('Segoe UI', $Size, $Style)
}
$uiFace      = @('Segoe UI Variable Text', 'Segoe UI')
$uiFaceDisp  = @('Segoe UI Variable Display', 'Segoe UI')
$fontTitle   = New-UiFont $uiFaceDisp 19 ([System.Drawing.FontStyle]::Bold)
$fontBrand   = New-UiFont $uiFaceDisp 21 ([System.Drawing.FontStyle]::Bold)
$fontSec     = New-UiFont $uiFace 10.5 ([System.Drawing.FontStyle]::Bold)
$fontMain    = New-UiFont $uiFace 9.5
$fontBold    = New-UiFont $uiFace 9.5 ([System.Drawing.FontStyle]::Bold)
$fontSmall   = New-UiFont $uiFace 8.5
$fontTiny    = New-UiFont $uiFace 7.5 ([System.Drawing.FontStyle]::Bold)
$fontPlay    = New-UiFont $uiFaceDisp 15 ([System.Drawing.FontStyle]::Bold)
$fontTile    = New-UiFont $uiFaceDisp 12 ([System.Drawing.FontStyle]::Bold)
$fontNav     = New-UiFont $uiFace 10 ([System.Drawing.FontStyle]::Bold)
$fontMono    = New-Object System.Drawing.Font('Consolas', 8.5)
$iconFace    = @('Segoe Fluent Icons', 'Segoe MDL2 Assets') | Where-Object { ([System.Drawing.FontFamily]::Families | ForEach-Object { $_.Name }) -contains $_ } | Select-Object -First 1
$fontIcon    = if ($iconFace) { New-Object System.Drawing.Font($iconFace, 12) } else { $null }

function Get-Shade([System.Drawing.Color]$c, [int]$d) {
    [System.Drawing.Color]::FromArgb($c.A, [Math]::Max(0, [Math]::Min(255, $c.R + $d)), [Math]::Max(0, [Math]::Min(255, $c.G + $d)), [Math]::Max(0, [Math]::Min(255, $c.B + $d)))
}
function New-RoundPath([float]$x, [float]$y, [float]$w, [float]$h, [float]$rad) {
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = [Math]::Min($rad * 2, [Math]::Min($w, $h))
    if ($d -le 0) { $p.AddRectangle((New-Object System.Drawing.RectangleF($x, $y, $w, $h))); return $p }
    $p.AddArc($x, $y, $d, $d, 180, 90)
    $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure()
    $p
}
function Get-Surface([System.Windows.Forms.Control]$c) {
    if ($c -and $c.Tag -is [hashtable] -and $c.Tag.ContainsKey('Surface')) { return $c.Tag.Surface }
    if ($c) { return $c.BackColor }
    $colBg
}
function Set-DarkTheme([System.Windows.Forms.Control]$c, [string]$theme = 'DarkMode_Explorer') {
    try { if ('CoopUi.Dwm' -as [type]) { [void][CoopUi.Dwm]::SetWindowTheme($c.Handle, $theme, $null) } } catch { }
}
function Set-DoubleBuffered([System.Windows.Forms.Control]$c) {
    $prop = $c.GetType().GetProperty('DoubleBuffered', [System.Reflection.BindingFlags]'NonPublic,Instance')
    if ($prop) { $prop.SetValue($c, $true, $null) }
}
function Get-AccentBrush([System.Drawing.RectangleF]$r, [int]$lift = 0) {
    $b = New-Object System.Drawing.Drawing2D.LinearGradientBrush($r, (Get-Shade $colHeader $lift), (Get-Shade $colAccent2 $lift), [System.Drawing.Drawing2D.LinearGradientMode]::Horizontal)
    $b
}
$script:txtCenter = [System.Windows.Forms.TextFormatFlags]'HorizontalCenter, VerticalCenter, SingleLine, EndEllipsis'
$script:txtLeft   = [System.Windows.Forms.TextFormatFlags]'Left, VerticalCenter, SingleLine, EndEllipsis'
$script:txtWrap   = [System.Windows.Forms.TextFormatFlags]'Left, Top, WordBreak'
$script:txtRaw    = [System.Windows.Forms.TextFormatFlags]'Left, VerticalCenter, SingleLine, EndEllipsis, NoPrefix'

# Theme art in bin\assets (written there by GTA6-Coop-Launcher.exe). Missing files just mean
# the launcher draws text instead. Loaded into memory so the files are never locked.
function Get-UiImage([string]$name, [int]$w = 0, [int]$h = 0) {
    $path = Join-Path (Join-Path $binDir 'assets') $name
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    try {
        $ms = New-Object System.IO.MemoryStream(, [System.IO.File]::ReadAllBytes($path))
        $src = [System.Drawing.Image]::FromStream($ms)
        if ($w -le 0 -or $h -le 0) { $w = $src.Width; $h = $src.Height }
        $out = New-Object System.Drawing.Bitmap($w, $h, [System.Drawing.Imaging.PixelFormat]::Format32bppPArgb)
        $g = [System.Drawing.Graphics]::FromImage($out)
        $g.InterpolationMode = 'HighQualityBicubic'; $g.PixelOffsetMode = 'HighQuality'; $g.CompositingQuality = 'HighQuality'
        $g.DrawImage($src, 0, 0, $w, $h)
        $g.Dispose(); $src.Dispose(); $ms.Dispose()
        $out
    } catch { $null }
}
$imgLogo = Get-UiImage 'vice-logo.png' 168 128
$imgDuo  = Get-UiImage 'vice-duo.png' 306 320

$form = New-Object System.Windows.Forms.Form
$form.Text = 'GTA VI Co-op Launcher'
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedSingle'
$form.MaximizeBox = $false
$form.BackColor = $colBg
$form.ForeColor = $colText
$form.Font = $fontMain
$form.ClientSize = New-Object System.Drawing.Size(1060, 760)
$form.AllowDrop = $true
Set-DoubleBuffered $form

# Dark Windows title bar (Windows 10 2004+ / 11); ignored where unsupported.
try {
    if (-not ('CoopUi.Dwm' -as [type])) {
        Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Runtime.InteropServices;
using System.Windows.Forms;
namespace CoopUi {
    public static class Dwm {
        [DllImport("dwmapi.dll")] public static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);
        [DllImport("uxtheme.dll", CharSet = CharSet.Unicode)] public static extern int SetWindowTheme(IntPtr hwnd, string app, string idList);
    }
    // ComboBox that paints over the light system border and arrow with the dark theme.
    public class DarkCombo : ComboBox {
        public Color Fill = Color.FromArgb(15, 17, 25);
        public Color Arrow = Color.FromArgb(140, 147, 168);
        protected override void WndProc(ref Message m) {
            base.WndProc(ref m);
            if (m.Msg == 0x000F || m.Msg == 0x0085) {
                using (Graphics g = Graphics.FromHwnd(this.Handle)) {
                    Rectangle r = this.ClientRectangle;
                    using (Pen p = new Pen(Fill, 1)) {
                        g.DrawRectangle(p, 0, 0, r.Width - 1, r.Height - 1);
                        g.DrawRectangle(p, 1, 1, r.Width - 3, r.Height - 3);
                    }
                    int bw = SystemInformation.VerticalScrollBarWidth + 2;
                    Rectangle ar = new Rectangle(r.Width - bw - 1, 1, bw, r.Height - 2);
                    using (SolidBrush b = new SolidBrush(Fill)) { g.FillRectangle(b, ar); }
                    g.SmoothingMode = SmoothingMode.AntiAlias;
                    int cx = ar.X + ar.Width / 2, cy = r.Height / 2;
                    using (Pen p = new Pen(Arrow, 1.6f)) {
                        g.DrawLines(p, new Point[] { new Point(cx - 4, cy - 2), new Point(cx, cy + 2), new Point(cx + 4, cy - 2) });
                    }
                }
            }
        }
    }
}
'@
    }
    $form.Add_HandleCreated({
        try {
            $one = 1
            [void][CoopUi.Dwm]::DwmSetWindowAttribute($form.Handle, 20, [ref]$one, 4)
            $round = 2   # rounded window corners on Windows 11
            [void][CoopUi.Dwm]::DwmSetWindowAttribute($form.Handle, 33, [ref]$round, 4)
        } catch { }
    })
} catch { }

# --- Generic painted controls ----------------------------------------------------------------
$script:paintCard = {
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear($s.BackColor)
    $path = New-RoundPath 0.5 0.5 ($s.Width - 1.5) ($s.Height - 1.5) 14
    $fill = New-Object System.Drawing.SolidBrush($s.Tag.Surface)
    $g.FillPath($fill, $path)
    $pen = New-Object System.Drawing.Pen($colCardEdge, 1)
    $g.DrawPath($pen, $path)
    if ($s.Tag.Title) {
        [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Tag.Title, $fontSec, (New-Object System.Drawing.Rectangle(20, 14, ($s.Width - 40), 22)), $colText, $script:txtRaw)
    }
    if ($s.Tag.Hint) {
        [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Tag.Hint, $fontSmall, (New-Object System.Drawing.Rectangle(20, 14, ($s.Width - 40), 22)), $colMuted, ([System.Windows.Forms.TextFormatFlags]'Right, VerticalCenter, SingleLine, EndEllipsis, NoPrefix'))
    }
    $fill.Dispose(); $pen.Dispose(); $path.Dispose()
}

function New-Card([System.Windows.Forms.Control]$parent, [int]$x, [int]$y, [int]$w, [int]$h, [string]$title, [string]$hint = '') {
    $p = New-Object System.Windows.Forms.Panel
    $p.Location = New-Object System.Drawing.Point($x, $y)
    $p.Size = New-Object System.Drawing.Size($w, $h)
    $p.BackColor = Get-Surface $parent
    $p.Tag = @{ Surface = $colCard; Title = $title; Hint = $hint }
    Set-DoubleBuffered $p
    $p.Add_Paint($script:paintCard)
    $parent.Controls.Add($p)
    $p
}

$script:paintButton = {
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    if ($s.Parent -and $s.Parent.Tag -is [hashtable] -and $s.Parent.Tag.PaintBg) {
        # button sits on a painted backdrop (the Play banner): draw that piece behind the corners
        $state = $g.Save()
        $g.TranslateTransform(-$s.Left, -$s.Top)
        & $s.Parent.Tag.PaintBg $s.Parent $g
        $g.Restore($state)
    } else {
        $g.Clear((Get-Surface $s.Parent))
    }
    $st = $s.Tag
    $rf = New-Object System.Drawing.RectangleF(0, 0, $s.Width, $s.Height)
    $path = New-RoundPath 0.5 0.5 ($s.Width - 1.5) ($s.Height - 1.5) $st.Radius
    $lift = if ($st.Down) { -14 } elseif ($st.Hover) { 16 } else { 0 }
    $fg = $s.ForeColor
    if (-not $s.Enabled) {
        $brush = New-Object System.Drawing.SolidBrush($colDisabled)
        $fg = Get-Shade $colMuted -40
    } elseif ($st.Gradient) {
        $brush = Get-AccentBrush $rf $lift
    } else {
        $brush = New-Object System.Drawing.SolidBrush((Get-Shade $s.BackColor $lift))
    }
    $g.FillPath($brush, $path)
    if ($st.Outline -and $s.Enabled) {
        $pen = New-Object System.Drawing.Pen((Get-Shade $s.BackColor 26), 1)
        $g.DrawPath($pen, $path); $pen.Dispose()
    }
    $rect = New-Object System.Drawing.Rectangle(6, 0, ($s.Width - 12), $s.Height)
    if ($st.Sub) {
        $r1 = New-Object System.Drawing.Rectangle(6, 0, ($s.Width - 12), [int]($s.Height * 0.60))
        $r2 = New-Object System.Drawing.Rectangle(6, [int]($s.Height * 0.62), ($s.Width - 12), [int]($s.Height * 0.32))
        [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Text, $s.Font, $r1, $fg, ([System.Windows.Forms.TextFormatFlags]'HorizontalCenter, Bottom, SingleLine, EndEllipsis'))
        [System.Windows.Forms.TextRenderer]::DrawText($g, $st.Sub, $fontSmall, $r2, (Get-Shade $fg -30), ([System.Windows.Forms.TextFormatFlags]'HorizontalCenter, Top, SingleLine, EndEllipsis'))
    } else {
        [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Text, $s.Font, $rect, $fg, $script:txtCenter)
    }
    $brush.Dispose(); $path.Dispose()
}
$script:hoverOn   = { $this.Tag.Hover = $true; $this.Invalidate() }
$script:hoverOff  = { $this.Tag.Hover = $false; $this.Tag.Down = $false; $this.Invalidate() }
$script:pressOn   = { $this.Tag.Down = $true; $this.Invalidate() }
$script:pressOff  = { $this.Tag.Down = $false; $this.Invalidate() }

# $bg picks the style: $colGreen = big gradient Play button, $colCyan = gradient primary action,
# anything else is a solid button of that colour (BackColor stays the fill, so code can recolour it).
function New-StyledBtn([System.Windows.Forms.Control]$parent, [string]$text, [int]$x, [int]$y, [int]$w, [int]$h, $bg, $fg = $null) {
    $b = New-Object System.Windows.Forms.Button
    $b.Text = $text
    $b.Location = New-Object System.Drawing.Point($x, $y)
    $b.Size = New-Object System.Drawing.Size($w, $h)
    $b.FlatStyle = 'Flat'
    $b.FlatAppearance.BorderSize = 0
    $b.UseVisualStyleBackColor = $false
    $gradient = ($bg -eq $colGreen) -or ($bg -eq $colCyan)
    $b.BackColor = $bg
    $b.ForeColor = if ($gradient) { [System.Drawing.Color]::White } elseif ($fg) { $fg } else { $colText }
    $b.Font = if ($gradient) { $fontBold } else { $fontMain }
    $b.Cursor = [System.Windows.Forms.Cursors]::Hand
    $b.Tag = @{ Gradient = $gradient; Radius = [Math]::Min(10, [int]($h / 2)); Hover = $false; Down = $false; Outline = (-not $gradient); Sub = '' }
    Set-DoubleBuffered $b
    $b.Add_Paint($script:paintButton)
    $b.Add_MouseEnter($script:hoverOn)
    $b.Add_MouseLeave($script:hoverOff)
    $b.Add_MouseDown($script:pressOn)
    $b.Add_MouseUp($script:pressOff)
    $b.Add_EnabledChanged({ $this.Invalidate() })
    $parent.Controls.Add($b)
    $b
}

$script:paintInputHost = {
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear((Get-Surface $s.Parent))
    $path = New-RoundPath 0.5 0.5 ($s.Width - 1.5) ($s.Height - 1.5) 8
    $fill = New-Object System.Drawing.SolidBrush($colInput)
    $g.FillPath($fill, $path)
    $edge = if ($s.Tag.Focus) { $colHeader } else { $colInputEdge }
    $pen = New-Object System.Drawing.Pen($edge, 1)
    $g.DrawPath($pen, $path)
    $fill.Dispose(); $pen.Dispose(); $path.Dispose()
}
function New-InputHost([System.Windows.Forms.Control]$parent, [int]$x, [int]$y, [int]$w) {
    $hp = New-Object System.Windows.Forms.Panel
    $hp.Location = New-Object System.Drawing.Point($x, $y)
    $hp.Size = New-Object System.Drawing.Size($w, 34)
    $hp.BackColor = $colInput
    $hp.Tag = @{ Surface = $colInput; Focus = $false }
    Set-DoubleBuffered $hp
    $hp.Add_Paint($script:paintInputHost)
    $parent.Controls.Add($hp)
    $hp
}

function New-TextInput([System.Windows.Forms.Control]$parent, [int]$x, [int]$y, [int]$w, [string]$val) {
    $hp = New-InputHost $parent $x $y $w
    $tb = New-Object System.Windows.Forms.TextBox
    $tb.BorderStyle = 'None'
    $tb.BackColor = $colInput
    $tb.ForeColor = $colText
    $tb.Font = $fontMain
    $tb.Location = New-Object System.Drawing.Point(12, 8)
    $tb.Size = New-Object System.Drawing.Size(($w - 24), 20)
    $tb.Text = $val
    $tb.Add_Enter({ $this.Parent.Tag.Focus = $true; $this.Parent.Invalidate() })
    $tb.Add_Leave({ $this.Parent.Tag.Focus = $false; $this.Parent.Invalidate() })
    $hp.Controls.Add($tb)
    $tb
}

$script:drawComboItem = {
    param($s, $e)
    if ($e.Index -lt 0) { return }
    $sel = ($e.State -band [System.Windows.Forms.DrawItemState]::Selected) -ne 0
    $editing = ($e.State -band [System.Windows.Forms.DrawItemState]::ComboBoxEdit) -ne 0
    $bgc = if ($sel -and -not $editing) { Get-Shade $colHeader -60 } else { $colInput }
    $br = New-Object System.Drawing.SolidBrush($bgc)
    $e.Graphics.FillRectangle($br, $e.Bounds)
    $br.Dispose()
    $r = New-Object System.Drawing.Rectangle(($e.Bounds.X + 4), $e.Bounds.Y, ($e.Bounds.Width - 4), $e.Bounds.Height)
    [System.Windows.Forms.TextRenderer]::DrawText($e.Graphics, [string]$s.Items[$e.Index], $s.Font, $r, $colText, $script:txtLeft)
}
function New-Drop([System.Windows.Forms.Control]$parent, [int]$x, [int]$y, [int]$w, [string[]]$items, [int]$sel) {
    $hp = New-InputHost $parent $x $y $w
    $cb = if ('CoopUi.DarkCombo' -as [type]) { New-Object CoopUi.DarkCombo } else { New-Object System.Windows.Forms.ComboBox }
    $cb.Add_HandleCreated({ Set-DarkTheme $this 'DarkMode_CFD' })
    if ($cb.GetType().FullName -eq 'CoopUi.DarkCombo') { $cb.Fill = $colInput; $cb.Arrow = $colMuted }
    $cb.DropDownStyle = 'DropDownList'
    $cb.FlatStyle = 'Flat'
    $cb.DrawMode = 'OwnerDrawFixed'
    $cb.ItemHeight = 22
    $cb.BackColor = $colInput
    $cb.ForeColor = $colText
    $cb.Font = $fontMain
    $cb.Location = New-Object System.Drawing.Point(4, 3)
    $cb.Size = New-Object System.Drawing.Size(($w - 8), 28)
    $cb.Cursor = [System.Windows.Forms.Cursors]::Hand
    $cb.Add_DrawItem($script:drawComboItem)
    foreach ($it in $items) { [void]$cb.Items.Add($it) }
    $cb.SelectedIndex = [Math]::Max(0, [Math]::Min($sel, $items.Count - 1))
    $hp.Controls.Add($cb)
    $cb
}

function Add-Lbl([System.Windows.Forms.Control]$parent, [string]$text, [int]$x, [int]$y, [int]$w, $color = $null) {
    $l = New-Object System.Windows.Forms.Label
    $l.Text = $text
    $l.Location = New-Object System.Drawing.Point($x, $y)
    $l.Size = New-Object System.Drawing.Size($w, 20)
    $l.ForeColor = if ($color) { $color } else { $colMuted }
    $l.BackColor = Get-Surface $parent
    $parent.Controls.Add($l)
    $l
}
# Small field caption above an input.
function Add-Field([System.Windows.Forms.Control]$parent, [string]$text, [int]$x, [int]$y, [int]$w) {
    $l = Add-Lbl $parent $text $x $y $w $colMuted
    $l.Font = $fontSmall
    $l
}

$script:paintToggle = {
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear((Get-Surface $s.Parent))
    $ty = [int](($s.Height - 20) / 2)
    $track = New-RoundPath 0.5 ($ty + 0.5) 37 19 9.5
    if ($s.Checked) {
        $br = Get-AccentBrush (New-Object System.Drawing.RectangleF(0, $ty, 38, 20)) $(if ($s.Tag.Hover) { 14 } else { 0 })
    } else {
        $br = New-Object System.Drawing.SolidBrush($(if ($s.Tag.Hover) { Get-Shade $colInputEdge 14 } else { $colInputEdge }))
    }
    $g.FillPath($br, $track)
    $kx = if ($s.Checked) { 21 } else { 3 }
    $knob = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::White)
    $g.FillEllipse($knob, $kx, ($ty + 3), 14, 14)
    $fg = if ($s.Enabled) { $colText } else { $colMuted }
    [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Text, $s.Font, (New-Object System.Drawing.Rectangle(48, 0, ($s.Width - 48), $s.Height)), $fg, $script:txtLeft)
    $br.Dispose(); $knob.Dispose(); $track.Dispose()
}
function New-Toggle([System.Windows.Forms.Control]$parent, [string]$text, [int]$x, [int]$y, [int]$w, [bool]$on) {
    $c = New-Object System.Windows.Forms.CheckBox
    $c.Text = $text
    $c.Location = New-Object System.Drawing.Point($x, $y)
    $c.Size = New-Object System.Drawing.Size($w, 28)
    $c.ForeColor = $colText
    $c.BackColor = Get-Surface $parent
    $c.Font = $fontMain
    $c.Checked = $on
    $c.Cursor = [System.Windows.Forms.Cursors]::Hand
    $c.Tag = @{ Hover = $false }
    Set-DoubleBuffered $c
    $c.Add_Paint($script:paintToggle)
    $c.Add_MouseEnter({ $this.Tag.Hover = $true; $this.Invalidate() })
    $c.Add_MouseLeave({ $this.Tag.Hover = $false; $this.Invalidate() })
    $parent.Controls.Add($c)
    $c
}

$script:paintTile = {
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear((Get-Surface $s.Parent))
    $rf = New-Object System.Drawing.RectangleF(0, 0, $s.Width, $s.Height)
    $path = New-RoundPath 1 1 ($s.Width - 2.5) ($s.Height - 2.5) 14
    $surface = if ($s.Checked) { New-Rgb 48 24 70 } elseif ($s.Tag.Hover) { Get-Shade $colCard 6 } else { $colCard }
    $fill = New-Object System.Drawing.SolidBrush($surface)
    $g.FillPath($fill, $path)
    if ($s.Checked) {
        $pb = Get-AccentBrush $rf
        $pen = New-Object System.Drawing.Pen($pb, 2)
    } else {
        $pen = New-Object System.Drawing.Pen($colCardEdge, 1)
    }
    $g.DrawPath($pen, $path)
    # radio dot
    $cx = $s.Width - 34; $cy = 20
    $ring = New-Object System.Drawing.Pen($(if ($s.Checked) { $colHeader } else { $colInputEdge }), 2)
    $g.DrawEllipse($ring, $cx, $cy, 16, 16)
    if ($s.Checked) {
        $dot = Get-AccentBrush (New-Object System.Drawing.RectangleF($cx, $cy, 16, 16))
        $g.FillEllipse($dot, ($cx + 4), ($cy + 4), 8, 8)
        $dot.Dispose()
    }
    [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Text, $fontTile, (New-Object System.Drawing.Rectangle(20, 16, ($s.Width - 70), 26)), $colText, $script:txtLeft)
    [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Tag.Desc, $fontSmall, (New-Object System.Drawing.Rectangle(20, 46, ($s.Width - 40), ($s.Height - 52))), $colMuted, $script:txtWrap)
    $fill.Dispose(); $pen.Dispose(); $ring.Dispose(); $path.Dispose()
}
function New-ModeTile([System.Windows.Forms.Control]$parent, [string]$title, [string]$desc, [int]$x, [int]$y, [int]$w, [int]$h) {
    $rb = New-Object System.Windows.Forms.RadioButton
    $rb.Text = $title
    $rb.Location = New-Object System.Drawing.Point($x, $y)
    $rb.Size = New-Object System.Drawing.Size($w, $h)
    $rb.BackColor = Get-Surface $parent
    $rb.ForeColor = $colText
    $rb.Cursor = [System.Windows.Forms.Cursors]::Hand
    $rb.Tag = @{ Desc = $desc; Hover = $false }
    Set-DoubleBuffered $rb
    $rb.Add_Paint($script:paintTile)
    $rb.Add_CheckedChanged({ $this.Invalidate() })
    $rb.Add_MouseEnter({ $this.Tag.Hover = $true; $this.Invalidate() })
    $rb.Add_MouseLeave({ $this.Tag.Hover = $false; $this.Invalidate() })
    $parent.Controls.Add($rb)
    $rb
}

# --- Sidebar -------------------------------------------------------------------------------
$sideW = 232
$side = New-Object System.Windows.Forms.Panel
$side.Location = New-Object System.Drawing.Point(0, 0)
$side.Size = New-Object System.Drawing.Size($sideW, 760)
$side.BackColor = $colSide
Set-DoubleBuffered $side
$side.Add_Paint({
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    $g.TextRenderingHint = 'ClearTypeGridFit'
    # sunset glow rising from the bottom of the sidebar
    $glowRect = New-Object System.Drawing.Rectangle(0, ($s.Height - 260), $s.Width, 260)
    $glow = New-Object System.Drawing.Drawing2D.LinearGradientBrush((New-Object System.Drawing.Rectangle(0, ($glowRect.Y - 1), $s.Width, ($glowRect.Height + 3))), [System.Drawing.Color]::FromArgb(0, 255, 61, 154), [System.Drawing.Color]::FromArgb(46, 255, 110, 90), [System.Drawing.Drawing2D.LinearGradientMode]::Vertical)
    $g.FillRectangle($glow, $glowRect); $glow.Dispose()
    if ($imgLogo) {
        $g.DrawImageUnscaled($imgLogo, [int](($s.Width - $imgLogo.Width) / 2), 18)
        [System.Windows.Forms.TextRenderer]::DrawText($g, 'C O - O P   L A U N C H E R', $fontTiny, (New-Object System.Drawing.Rectangle(0, 150, $s.Width, 16)), $colMuted, $script:txtCenter)
    } else {
        [System.Windows.Forms.TextRenderer]::DrawText($g, 'GTA VI', $fontBrand, (New-Object System.Drawing.Point(22, 24)), $colText)
        [System.Windows.Forms.TextRenderer]::DrawText($g, 'C O - O P   L A U N C H E R', $fontTiny, (New-Object System.Drawing.Point(25, 62)), $colMuted)
        $bar = Get-AccentBrush (New-Object System.Drawing.RectangleF(25, 84, 64, 3))
        $g.FillRectangle($bar, 25, 84, 64, 3); $bar.Dispose()
    }
    $sep = New-Object System.Drawing.Pen((New-Rgb 42 26 66), 1)
    $g.DrawLine($sep, ($s.Width - 1), 0, ($s.Width - 1), $s.Height); $sep.Dispose()
})
$form.Controls.Add($side)

$script:navItems = @()
$script:curPage = ''
$script:paintNav = {
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear($colSide)
    $active = ($script:curPage -eq $s.Tag.Key)
    if ($active -or $s.Tag.Hover) {
        $path = New-RoundPath 0.5 0.5 ($s.Width - 1.5) ($s.Height - 1.5) 10
        $br = New-Object System.Drawing.SolidBrush($(if ($active) { New-Rgb 44 26 72 } else { New-Rgb 28 17 46 }))
        $g.FillPath($br, $path); $br.Dispose(); $path.Dispose()
    }
    if ($active) {
        $ab = Get-AccentBrush (New-Object System.Drawing.RectangleF(0, 10, 4, ($s.Height - 20)))
        $g.FillRectangle($ab, 0, 12, 3, ($s.Height - 24)); $ab.Dispose()
    }
    $fg = if ($active) { $colText } else { $colMuted }
    if ($fontIcon -and $s.Tag.Icon) {
        $ic = if ($active) { $colHeader } else { $colMuted }
        [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Tag.Icon, $fontIcon, (New-Object System.Drawing.Rectangle(14, 0, 28, $s.Height)), $ic, $script:txtCenter)
    }
    [System.Windows.Forms.TextRenderer]::DrawText($g, $s.Tag.Text, $fontNav, (New-Object System.Drawing.Rectangle(50, 0, ($s.Width - 60), $s.Height)), $fg, $script:txtLeft)
    if ($s.Tag.Badge) {
        $bb = New-Object System.Drawing.SolidBrush($colAmber)
        $g.FillEllipse($bb, ($s.Width - 22), (($s.Height / 2) - 4), 8, 8); $bb.Dispose()
    }
}
function New-NavItem([string]$key, [string]$icon, [string]$text, [int]$y) {
    $n = New-Object System.Windows.Forms.Panel
    $n.Location = New-Object System.Drawing.Point(14, $y)
    $n.Size = New-Object System.Drawing.Size(($sideW - 28), 44)
    $n.BackColor = $colSide
    $n.Cursor = [System.Windows.Forms.Cursors]::Hand
    $n.Tag = @{ Key = $key; Icon = $icon; Text = $text; Hover = $false; Badge = $false }
    Set-DoubleBuffered $n
    $n.Add_Paint($script:paintNav)
    $n.Add_MouseEnter({ $this.Tag.Hover = $true; $this.Invalidate() })
    $n.Add_MouseLeave({ $this.Tag.Hover = $false; $this.Invalidate() })
    $n.Add_Click({ Show-Page $this.Tag.Key })
    $side.Controls.Add($n)
    $script:navItems += $n
    $n
}
$navPlay    = New-NavItem 'play'    ([string][char]0xE768) 'Play'               180
$navCoop    = New-NavItem 'coop'    ([string][char]0xE716) 'Co-op'              228
$navLive    = New-NavItem 'live'    ([string][char]0xE7F4) 'Live session'       276
$navInstall = New-NavItem 'install' ([string][char]0xE896) 'Install && game'    324
$navUpdates = New-NavItem 'updates' ([string][char]0xE895) 'Updates && debug'   372

# Profile chip at the bottom of the sidebar (reads $lblHeaderPlayer, which the logic keeps current)
$lblHeaderPlayer = New-Object System.Windows.Forms.Label
$lblHeaderPlayer.Text = "Player: $initName"
$lblHeaderPlayer.Visible = $false
$side.Controls.Add($lblHeaderPlayer)
$lblGpu = New-Object System.Windows.Forms.Label
$lblGpu.Text = "$gpuName" + $(if ($gpuDriver) { "  ·  driver $gpuDriver" } else { '' })
$lblGpu.Visible = $false
$side.Controls.Add($lblGpu)

$chip = New-Object System.Windows.Forms.Panel
$chip.Location = New-Object System.Drawing.Point(14, 640)
$chip.Size = New-Object System.Drawing.Size(($sideW - 28), 100)
$chip.BackColor = [System.Drawing.Color]::Transparent
Set-DoubleBuffered $chip
$chip.Add_Paint({
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    $path = New-RoundPath 0.5 0.5 ($s.Width - 1.5) 58 12
    $br = New-Object System.Drawing.SolidBrush((New-Rgb 28 17 46))
    $g.FillPath($br, $path); $br.Dispose(); $path.Dispose()
    $name = ($lblHeaderPlayer.Text -replace '^Player:\s*', '')
    $initial = if ($name) { $name.Substring(0, 1).ToUpper() } else { '?' }
    $av = Get-AccentBrush (New-Object System.Drawing.RectangleF(12, 13, 34, 34))
    $g.FillEllipse($av, 12, 13, 34, 34); $av.Dispose()
    [System.Windows.Forms.TextRenderer]::DrawText($g, $initial, $fontSec, (New-Object System.Drawing.Rectangle(12, 13, 34, 34)), [System.Drawing.Color]::White, $script:txtCenter)
    [System.Windows.Forms.TextRenderer]::DrawText($g, $name, $fontBold, (New-Object System.Drawing.Rectangle(56, 11, ($s.Width - 64), 20)), $colText, $script:txtLeft)
    [System.Windows.Forms.TextRenderer]::DrawText($g, $gpuVendor + ' GPU', $fontSmall, (New-Object System.Drawing.Rectangle(56, 30, ($s.Width - 64), 18)), $colMuted, $script:txtLeft)
    [System.Windows.Forms.TextRenderer]::DrawText($g, "Launcher $LAUNCHER_EDITION", $fontSmall, (New-Object System.Drawing.Rectangle(4, 70, ($s.Width - 8), 18)), (Get-Shade $colMuted -30), $script:txtLeft)
})
$side.Controls.Add($chip)
$lblHeaderPlayer.Add_TextChanged({ $chip.Invalidate() })

# --- Page header & status chips -----------------------------------------------------------
$contentX = $sideW + 32
$contentW = 1060 - $contentX - 32

$lblPageTitle = New-Object System.Windows.Forms.Label
$lblPageTitle.Location = New-Object System.Drawing.Point($contentX, 22)
$lblPageTitle.Size = New-Object System.Drawing.Size($contentW, 38)
$lblPageTitle.Font = $fontTitle
$lblPageTitle.UseMnemonic = $false
$lblPageTitle.ForeColor = $colText
$lblPageTitle.BackColor = $colBg
$form.Controls.Add($lblPageTitle)

$lblPageSub = New-Object System.Windows.Forms.Label
$lblPageSub.Location = New-Object System.Drawing.Point(($contentX + 2), 60)
$lblPageSub.Size = New-Object System.Drawing.Size($contentW, 20)
$lblPageSub.ForeColor = $colMuted
$lblPageSub.BackColor = $colBg
$form.Controls.Add($lblPageSub)

# The logic writes "name: STATE   |   name: STATE ..." here; the strip below draws it as chips.
$lblStatusBar = New-Object System.Windows.Forms.Label
$lblStatusBar.Visible = $false
$form.Controls.Add($lblStatusBar)

$statusStrip = New-Object System.Windows.Forms.Panel
$statusStrip.Location = New-Object System.Drawing.Point($contentX, 88)
$statusStrip.Size = New-Object System.Drawing.Size($contentW, 26)
$statusStrip.BackColor = $colBg
Set-DoubleBuffered $statusStrip
$statusStrip.Add_Paint({
    param($s, $e)
    $g = $e.Graphics
    $g.SmoothingMode = 'AntiAlias'
    $x = 0
    foreach ($part in ($lblStatusBar.Text -split '\|')) {
        $t = $part.Trim()
        if (-not $t) { continue }
        $val = ($t -split ':', 2)[-1].Trim()
        $dotCol = if ($val -match '^OK') { $colGreen } elseif ($val -match 'NOT SET|MISSING|FAIL') { $colAmber } else { $colCyan }
        $sz = [System.Windows.Forms.TextRenderer]::MeasureText($t, $fontSmall)
        $w = $sz.Width + 30
        if ($x + $w -gt $s.Width) { break }
        $path = New-RoundPath ($x + 0.5) 0.5 ($w - 1) 24 12
        $br = New-Object System.Drawing.SolidBrush($colCard)
        $g.FillPath($br, $path); $br.Dispose()
        $pen = New-Object System.Drawing.Pen($colCardEdge, 1)
        $g.DrawPath($pen, $path); $pen.Dispose(); $path.Dispose()
        $db = New-Object System.Drawing.SolidBrush($dotCol)
        $g.FillEllipse($db, ($x + 11), 9, 7, 7); $db.Dispose()
        [System.Windows.Forms.TextRenderer]::DrawText($g, $t, $fontSmall, (New-Object System.Drawing.Rectangle(($x + 22), 0, ($w - 26), 25)), $colText, $script:txtLeft)
        $x += $w + 8
    }
})
$form.Controls.Add($statusStrip)
$lblStatusBar.Add_TextChanged({ $statusStrip.Invalidate() })

# --- Pages ---------------------------------------------------------------------------------
$pageY = 132
$pageH = 420
$script:pages = @{}
$script:pageInfo = @{
    play    = @('Play', 'Pick a profile and start the game.')
    coop    = @('Co-op', 'Your name, the connection to your friend and handy tools.')
    live    = @('Live session', 'Real-time status and controls while the game runs.')
    install = @('Install & game', 'Game executable, larp and the co-op mod.')
    updates = @('Updates & debug', 'New releases from GitHub, roll back and debug options.')
}
function New-Page([string]$key) {
    $p = New-Object System.Windows.Forms.Panel
    $p.Location = New-Object System.Drawing.Point($contentX, $pageY)
    $p.Size = New-Object System.Drawing.Size($contentW, $pageH)
    $p.BackColor = $colBg
    $p.Visible = $false
    $p.AllowDrop = $true
    Set-DoubleBuffered $p
    $p.Add_DragEnter({
        param($s, $e)
        if ($e.Data.GetDataPresent([System.Windows.Forms.DataFormats]::FileDrop)) { $e.Effect = [System.Windows.Forms.DragDropEffects]::Copy }
    })
    $p.Add_DragDrop({
        param($s, $e)
        $dropped = $e.Data.GetData([System.Windows.Forms.DataFormats]::FileDrop)
        if ($dropped -and $dropped.Count -gt 0) {
            Show-Page 'install'
            if (-not (Set-ScarlettExePath $dropped[0] -VerifyHash)) { Log-Msg "Dropped item did not contain game_scarlett_master.exe: $($dropped[0])" }
        }
    })
    $form.Controls.Add($p)
    $script:pages[$key] = $p
    $p
}
function Show-Page([string]$key) {
    if (-not $script:pages.ContainsKey($key)) { return }
    $script:curPage = $key
    foreach ($k in $script:pages.Keys) { $script:pages[$k].Visible = ($k -eq $key) }
    $lblPageTitle.Text = $script:pageInfo[$key][0]
    $lblPageSub.Text = $script:pageInfo[$key][1]
    foreach ($n in $script:navItems) { $n.Invalidate() }
}

$pgPlay    = New-Page 'play'
$pgCoop    = New-Page 'coop'
$pgLive    = New-Page 'live'
$pgInstall = New-Page 'install'
$pgUpdates = New-Page 'updates'
$cardW = $contentW
$half = [int](($cardW - 16) / 2)

# --- PLAY ----------------------------------------------------------------------------------
# Vice City banner: sunset sky, striped retro sun, Jason & Lucia, welcome text and PLAY.
$heroH = 250
$script:paintHeroBg = {
    param($s, $g)
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear($colBg)
    $w = $s.Width; $h = $s.Height
    $clip = New-RoundPath 0.5 0.5 ($w - 1.5) ($h - 1.5) 16
    $state = $g.Save()
    $g.SetClip($clip, [System.Drawing.Drawing2D.CombineMode]::Intersect)
    $sky = New-Object System.Drawing.Drawing2D.LinearGradientBrush((New-Object System.Drawing.Rectangle(0, -1, $w, ($h + 3))), $colBg, $colBg, [System.Drawing.Drawing2D.LinearGradientMode]::Vertical)
    $blend = New-Object System.Drawing.Drawing2D.ColorBlend(4)
    $blend.Colors = [System.Drawing.Color[]]@((New-Rgb 28 11 58), (New-Rgb 88 24 116), (New-Rgb 214 54 130), (New-Rgb 255 146 86))
    $blend.Positions = [single[]]@(0, 0.42, 0.8, 1)
    $sky.InterpolationColors = $blend
    $g.FillRectangle($sky, 0, 0, $w, $h)
    # retro sun, cut by sky-coloured stripes in its lower half
    $sd = 236; $sx = $w - 318; $sy = 30
    $sunRect = New-Object System.Drawing.Rectangle($sx, $sy, $sd, $sd)
    $sun = New-Object System.Drawing.Drawing2D.LinearGradientBrush($sunRect, (New-Rgb 255 232 128), (New-Rgb 255 64 150), [System.Drawing.Drawing2D.LinearGradientMode]::Vertical)
    $g.FillEllipse($sun, $sunRect); $sun.Dispose()
    for ($i = 0; $i -lt 6; $i++) {
        $yy = $sy + 112 + $i * 19
        $g.FillRectangle($sky, ($sx - 2), $yy, ($sd + 4), (3 + $i))
    }
    $sky.Dispose()
    # neon horizon
    $hz = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(150, 46, 226, 214), 2)
    $g.DrawLine($hz, 0, ($h - 46), $w, ($h - 46)); $hz.Dispose()
    if ($imgDuo) { $g.DrawImageUnscaled($imgDuo, ($w - $imgDuo.Width - 10), 6) }
    # darken the left side so the text stays readable
    $fadeRect = New-Object System.Drawing.Rectangle(0, 0, [int]($w * 0.66), $h)
    $fadeBrushRect = New-Object System.Drawing.Rectangle(-1, 0, ($fadeRect.Width + 4), $h)   # wider than the fill: no wrap-around seam
    $fade = New-Object System.Drawing.Drawing2D.LinearGradientBrush($fadeBrushRect, [System.Drawing.Color]::FromArgb(190, 18, 8, 36), [System.Drawing.Color]::FromArgb(0, 18, 8, 36), [System.Drawing.Drawing2D.LinearGradientMode]::Horizontal)
    $g.FillRectangle($fade, $fadeRect); $fade.Dispose()
    $g.Restore($state)
    $edge = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(70, 255, 140, 200), 1)
    $g.DrawPath($edge, $clip); $edge.Dispose(); $clip.Dispose()
}
$script:paintHero = {
    param($s, $e)
    $g = $e.Graphics
    & $script:paintHeroBg $s $g
    $name = ($lblHeaderPlayer.Text -replace '^Player:\s*', '')
    [System.Windows.Forms.TextRenderer]::DrawText($g, 'V I C E   C I T Y   ·   L E O N I D A', $fontTiny, (New-Object System.Drawing.Rectangle(30, 26, 420, 16)), $colCyan, $script:txtRaw)
    [System.Windows.Forms.TextRenderer]::DrawText($g, "Welcome back, $name", $fontTitle, (New-Object System.Drawing.Rectangle(28, 44, 440, 40)), [System.Drawing.Color]::White, $script:txtRaw)
    [System.Windows.Forms.TextRenderer]::DrawText($g, 'Two players, one Vice City. The host keeps the story, the friend jumps in.', $fontMain, (New-Object System.Drawing.Rectangle(30, 88, 400, 40)), (New-Rgb 242 222 250), ($script:txtWrap -bor [System.Windows.Forms.TextFormatFlags]::NoPrefix))
    [System.Windows.Forms.TextRenderer]::DrawText($g, 'F5  co-op menu        F9  network panel        ' + $LAUNCHER_EDITION, $fontSmall, (New-Object System.Drawing.Rectangle(30, ($s.Height - 34), 440, 20)), (New-Rgb 255 226 236), $script:txtRaw)
}
$cHero = New-Object System.Windows.Forms.Panel
$cHero.Location = New-Object System.Drawing.Point(0, 0)
$cHero.Size = New-Object System.Drawing.Size($cardW, $heroH)
$cHero.BackColor = $colBg
$cHero.Tag = @{ Surface = $colBg; PaintBg = $script:paintHeroBg }
Set-DoubleBuffered $cHero
$cHero.Add_Paint($script:paintHero)
$pgPlay.Controls.Add($cHero)
$lblHeaderPlayer.Add_TextChanged({ $cHero.Invalidate($true) })

$btnPlay = New-StyledBtn $cHero 'PLAY' 30 134 210 66 $colGreen ([System.Drawing.Color]::White)
$btnPlay.Font = $fontPlay
$btnPlay.Tag.Radius = 14
$btnPlay.Tag.Sub = 'Start the selected profile'
# Fail-safe: same profile, co-op mod switched off (for when the mod crashes or breaks the screen).
$btnSafe = New-StyledBtn $cHero 'Safe start  (mod off)' 254 148 178 38 ([System.Drawing.Color]::FromArgb(64, 30, 74)) $colAmber
$btnSafe.Font = $fontBold

$rowY = $heroH + 16
$rowH = 420 - $rowY
$tileW = 210
$rbCoop = New-ModeTile $pgPlay 'Online Co-op' 'Separate data-coop\ save, live name HUD over your friend and the F5 co-op menu.' 0 $rowY $tileW $rowH
$rbSp   = New-ModeTile $pgPlay 'Singleplayer' 'Your normal data\ playthrough. The co-op mod stays completely switched off.' ($tileW + 16) $rowY $tileW $rowH
$lastMode = Get-Val $stCfg 'mode' 'coop'
if ($lastMode -eq 'sp') { $rbSp.Checked = $true } else { $rbCoop.Checked = $true }

$optX = 2 * ($tileW + 16)
$cPlay = New-Card $pgPlay $optX $rowY ($cardW - $optX) $rowH ''
Add-Field $cPlay 'CONSOLE PROFILE' 20 16 220 | Out-Null
$cbConsole = New-Drop $cPlay 20 36 ($cardW - $optX - 40) @('Xbox Series X', 'Xbox Series S (Low VRAM)') $(if ((Get-Val $stCfg 'console' 'x') -eq 's') { 1 } else { 0 })
Add-Field $cPlay 'FPS CAP' 20 80 120 | Out-Null
$fpsMap = @('30', '40', '60')
$fpsCur = Get-Val $opt 'frame_rate' '60'
$fpsIdx = [Array]::IndexOf($fpsMap, $fpsCur); if ($fpsIdx -lt 0) { $fpsIdx = 2 }
$cbFps = New-Drop $cPlay 20 100 ($cardW - $optX - 40) @('30 fps', '40 fps', '60 fps') $fpsIdx

# --- CO-OP ---------------------------------------------------------------------------------
$cCoop = New-Card $pgCoop 0 0 $cardW 124 'Identity' 'Shown in the HUD, the F5 menu and as your host-save id'
Add-Field $cCoop 'PLAYER NAME' 20 46 260 | Out-Null
$tbName = New-TextInput $cCoop 20 66 300 $initName
$tbName.MaxLength = 24
$tbName.Font = $fontBold
$lblNameHint = Add-Lbl $cCoop 'Letters, numbers, spaces - max 24' 20 100 300 $colMuted
$lblNameHint.Font = $fontSmall
$chkHud      = New-Toggle $cCoop 'Name HUD over players' 360 62 200 ($initHud -in 'on', 'true', '1', 'yes')
$chkAutoConn = New-Toggle $cCoop 'Auto-join on start' 570 62 170 ($initAuto -in 'on', 'true', '1', 'yes')

$cConn = New-Card $pgCoop 0 140 $cardW 160 'Connection' 'Host shares an invite, the friend pastes it'
Add-Field $cConn 'ROLE' 20 46 120 | Out-Null
$cbRole = New-Drop $cConn 20 66 120 @('Host', 'Join') $(if ($initRole -eq 'join') { 1 } else { 0 })
Add-Field $cConn 'HOST IP:PORT' 156 46 220 | Out-Null
$tbHost = New-TextInput $cConn 156 66 230 (Get-Val $coop 'host' '127.0.0.1:27960')
Add-Field $cConn 'SESSION TOKEN' 402 46 200 | Out-Null
$tbToken = New-TextInput $cConn 402 66 200 (Get-Val $coop 'token' 'coop-dev-1234')
$chkUpnp = New-Toggle $cConn 'UPnP' 622 69 110 ((Get-Val $coop 'upnp' 'on') -in 'on', 'true', '1', 'yes')

$bw = [int](($cardW - 40 - 4 * 10) / 5)
$btnSaveCoop  = New-StyledBtn $cConn 'Save && apply live' 20 112 $bw 34 $colCyan
$btnCopyInv   = New-StyledBtn $cConn 'Copy invite' (20 + ($bw + 10)) 112 $bw 34 $colBtn
$btnPasteInv  = New-StyledBtn $cConn 'Paste invite && join' (20 + 2 * ($bw + 10)) 112 $bw 34 $colBtn
$btnClone     = New-StyledBtn $cConn $(if ($initRole -eq 'join') { 'Use Host Save' } else { 'Reset Co-op Save' }) (20 + 3 * ($bw + 10)) 112 $bw 34 $colBtn
$btnBot       = New-StyledBtn $cConn 'Solo bot' (20 + 4 * ($bw + 10)) 112 $bw 34 $colBtn

$cTools = New-Card $pgCoop 0 316 $cardW 104 'Tools'
$btnFirewall  = New-StyledBtn $cTools 'Allow firewall (UDP 27960)' 20 52 200 34 $colBtn
$btnUpnpTest  = New-StyledBtn $cTools 'Test UPnP' 230 52 120 34 $colBtn
$btnLogs      = New-StyledBtn $cTools 'Open logs' 360 52 120 34 $colBtn
$btnClean     = New-StyledBtn $cTools 'Clean up folder' 490 52 130 34 $colBtn
$btnPack      = New-StyledBtn $cTools 'Build zips' 630 52 ($cardW - 650) 34 $colBtn

# --- LIVE ----------------------------------------------------------------------------------
$cLive = New-Card $pgLive 0 0 $cardW 140 'Status'
$lblLiveConn = Add-Lbl $cLive 'GAME: Not running  —  Launch Online Co-op to see live players, ping, UPnP invite & controls.' 20 50 ($cardW - 40) $colMuted
$lblLiveConn.Font = $fontSec
$lblLiveConn.Size = New-Object System.Drawing.Size(($cardW - 40), 26)
$lblLiveConn.UseMnemonic = $false  # show "&" in the live text as-is
$lblLiveStats = Add-Lbl $cLive 'You: ---   |   Peer: ---' 20 84 ($cardW - 40) $colText
$lblLiveStats.Font = $fontMain
$lblLiveStats.Size = New-Object System.Drawing.Size(($cardW - 40), 42)

$cLiveCtl = New-Card $pgLive 0 156 $cardW 150 'Controls' 'Work while the game runs in Online Co-op'
$lw = [int](($cardW - 40 - 2 * 12) / 3)
$btnLiveNet   = New-StyledBtn $cLiveCtl 'Connect / Host Live' 20 52 $lw 36 $colBtnLive
$btnLiveTp    = New-StyledBtn $cLiveCtl 'Teleport to Peer' (20 + $lw + 12) 52 $lw 36 $colBtnLive
$btnLiveCash  = New-StyledBtn $cLiveCtl 'Send $1,000' (20 + 2 * ($lw + 12)) 52 $lw 36 $colBtnLive
$btnLiveMenu  = New-StyledBtn $cLiveCtl 'Toggle F5 menu' 20 98 $lw 36 $colBtnLive
$btnLiveSave  = New-StyledBtn $cLiveCtl 'Save P2 on host' (20 + $lw + 12) 98 $lw 36 $colBtnLive
$btnResync    = New-StyledBtn $cLiveCtl 'Resync Player 2' (20 + 2 * ($lw + 12)) 98 $lw 36 $colBtnLive
$btnResync.Enabled = $false
foreach ($b in @($btnLiveNet, $btnLiveTp, $btnLiveCash, $btnLiveMenu, $btnLiveSave)) {
    $b.Enabled = $false
}
$cLiveHelp = New-Card $pgLive 0 322 $cardW 98 'Stuck or rubber-banding?'
$lh = Add-Lbl $cLiveHelp 'Use Resync Player 2 first. If the screen breaks or the game crashes, go to Play and use Safe start (mod off), then send logs\coop-mod.log.' 20 50 ($cardW - 40) $colMuted
$lh.Size = New-Object System.Drawing.Size(($cardW - 40), 40)

# --- INSTALL -------------------------------------------------------------------------------
$cUpd = New-Card $pgInstall 0 0 $cardW 140 'Game executable' 'Drag & drop game_scarlett_master.exe anywhere'
Add-Field $cUpd 'GAME_SCARLETT_MASTER.EXE' 20 46 300 | Out-Null
$tbScarlett = New-TextInput $cUpd 20 66 ($cardW - 300) ''
$tbScarlett.ReadOnly = $true
$btnFindGame = New-StyledBtn $cUpd 'Auto-find' ($cardW - 268) 66 120 34 $colBtnLive
$btnGameDir  = New-StyledBtn $cUpd 'Browse...' ($cardW - 138) 66 118 34 $colBtn
$lblScarlettBadge = Add-Lbl $cUpd 'Drag && drop game_scarlett_master.exe here' 20 108 ($cardW - 40) $colMuted
$lblScarlettBadge.Font = $fontBold

$cSrc = New-Card $pgInstall 0 156 $cardW 116 'Sources'
Add-Field $cSrc 'LARP CHANNEL' 20 46 300 | Out-Null
$chanKeys = @('auto', 'nvidia', 'amd-official', 'amd-iceboerg')
$chanLabels = @(
    "Auto: larp-amd (recommended, any GPU)",
    'NVIDIA — Official gamingwithhomie/larp',
    'AMD — Official gamingwithhomie/larp (AMD)',
    'AMD — iceboerg00/larp-amd (4.x)'
)
$curChan = Get-Val $srcCfg 'larp_channel' 'auto'
$chanIdx = [Array]::IndexOf($chanKeys, $curChan); if ($chanIdx -lt 0) { $chanIdx = 0 }
$cbChan = New-Drop $cSrc 20 66 340 $chanLabels $chanIdx
Add-Field $cSrc 'CO-OP MOD (GOOGLE DRIVE LINK OR FILE ID)' 380 46 340 | Out-Null
$tbDrive = New-TextInput $cSrc 380 66 ($cardW - 400) (Get-Val $srcCfg 'gdrive_mod_url' 'PASTE_GOOGLE_DRIVE_LINK_OR_FILE_ID_HERE')

$cFix = New-Card $pgInstall 0 288 $cardW 132 'Repair & install' 'Missing pieces are downloaded automatically'
$fw = [int](($cardW - 40 - 2 * 12) / 3)
$btnFixAll   = New-StyledBtn $cFix 'Fix && install everything' 20 56 $fw 46 $colCyan
$btnFixAll.Tag.Sub = 'larp + mod + game check'
$btnUpdLarp  = New-StyledBtn $cFix 'Update larp (GitHub)' (20 + $fw + 12) 56 $fw 46 $colBtn
$btnUpdMod   = New-StyledBtn $cFix 'Update mod (Google Drive)' (20 + 2 * ($fw + 12)) 56 $fw 46 $colBtn

# --- UPDATES & DEBUG -----------------------------------------------------------------------
$cDbg = New-Card $pgUpdates 0 0 $cardW 152 'Co-op updates' 'From the project''s GitHub releases'
$lblUpd = Add-Lbl $cDbg "Installed: $LAUNCHER_EDITION  |  Updates: not checked yet" 20 50 ($cardW - 40) $colText
$lblUpd.Font = $fontSec
$lblUpd.Size = New-Object System.Drawing.Size(($cardW - 40), 26)
$lblUpd.AutoEllipsis = $true
$btnUpdInstall  = New-StyledBtn $cDbg 'Install update' 20 94 160 38 $colCyan
$btnUpdInstall.Enabled = $false
$btnUpdSkip     = New-StyledBtn $cDbg 'Skip version' 190 94 130 38 $colBtn
$btnUpdSkip.Enabled = $false
$btnRollback    = New-StyledBtn $cDbg 'Roll back last update' 330 94 180 38 $colBtn
$btnUpdCheck    = New-StyledBtn $cDbg 'Check now' 520 94 100 38 $colBtnLive
$btnUpdNotes    = New-StyledBtn $cDbg 'Release page' 630 94 ($cardW - 650) 38 $colBtn
$btnUpdInstall.Add_EnabledChanged({ $navUpdates.Tag.Badge = $btnUpdInstall.Enabled; $navUpdates.Invalidate() })

$cPrefs = New-Card $pgUpdates 0 168 $cardW 160 'Preferences'
$chkUpdAuto        = New-Toggle $cPrefs 'Check for updates on start' 20 50 300 ((Get-Val $updCfg 'auto_check' 'on') -in $onValues)
$chkUpdAutoInstall = New-Toggle $cPrefs 'Install updates automatically' 20 84 300 ((Get-Val $updCfg 'auto_install' 'off') -in $onValues)
$chkHostSync       = New-Toggle $cPrefs 'Join: sync the host''s story first' 20 118 300 ((Get-Val $coop 'sync_host_save' 'on') -notin @('off', 'false', '0', 'no'))
$chkDbgPanel       = New-Toggle $cPrefs 'In-game network panel (F9)' 380 50 300 ((Get-Val $coop 'debug_overlay' 'off') -in $onValues)
$chkDbgLog         = New-Toggle $cPrefs 'Detailed debug log' 380 84 300 ((Get-Val $coop 'log_level' 'info') -in @('debug', 'trace'))
$chkLarpAuto       = New-Toggle $cPrefs 'Keep larp up to date automatically' 380 118 300 ((Get-Val $updCfg 'larp_auto_update' 'on') -in $onValues)

$cDiag = New-Card $pgUpdates 0 344 $cardW 76 ''
$lblDiag = Add-Lbl $cDiag 'Something off? Send this file to the other player:' 20 28 400 $colMuted
$btnModLog  = New-StyledBtn $cDiag 'Open coop-mod.log' ($cardW - 200) 20 180 36 $colBtn

$tip = New-Object System.Windows.Forms.ToolTip
$tip.SetToolTip($btnSafe, 'Starts the selected profile with the co-op mod switched OFF. Use it if the mod crashes the game or breaks the screen.')
$tip.SetToolTip($btnUpdInstall, 'Backs up your current mod + launcher, then installs the new release. Roll Back restores the backup.')
$tip.SetToolTip($btnRollback, 'Restores the files saved before the last update (also works for Update Mod).')
$tip.SetToolTip($chkUpdAutoInstall, 'Install new releases automatically on start (a backup is still made).')
$tip.SetToolTip($chkLarpAuto, 'On start, download and install the newest larp-amd (or the LARP CHANNEL picked on the Install page). A backup is made first; Roll back last update restores it.')
$tip.SetToolTip($chkDbgPanel, 'Live ping, jitter, playback delay, guessed-ahead %, packets and Player 2 distance under the HUD badge. F9 toggles it in-game.')
$tip.SetToolTip($chkDbgLog, 'Writes extra detail to logs\coop-mod.log (use when reporting a problem).')
$tip.SetToolTip($chkHostSync, 'When joining, download the Host''s current story save before the game starts.')
$tip.SetToolTip($btnResync, 'Fail-safe: clears Player 2''s buffered movement when they are stuck or rubber-banding.')
$tip.SetToolTip($btnCopyInv, 'Copies "IP | token" so your friend can paste it.')

# --- Activity log --------------------------------------------------------------------------
$cLog = New-Card $form $contentX 568 $contentW 172 'Activity'
$cLog.BackColor = $colBg
$tbLog = New-Object System.Windows.Forms.TextBox
$tbLog.Location = New-Object System.Drawing.Point(18, 44)
$tbLog.Size = New-Object System.Drawing.Size(($contentW - 36), 114)
$tbLog.Multiline = $true
$tbLog.ReadOnly = $true
$tbLog.ScrollBars = 'None'   # the mouse wheel still scrolls; the newest line is always shown
$tbLog.BackColor = $colCard
$tbLog.ForeColor = New-Rgb 196 236 228
$tbLog.Font = $fontMono
$tbLog.BorderStyle = 'None'
$tbLog.Add_HandleCreated({ Set-DarkTheme $this })
$cLog.Controls.Add($tbLog)

Show-Page 'play'
$form.ActiveControl = $btnPlay

# --- Live IPC State ---
$script:liveStatus = $null
$script:lastLoggedPeer = ''
$script:lastLoggedToast = ''

function Log-Msg([string]$msg) {
    $ts = (Get-Date).ToString('HH:mm:ss')
    $tbLog.AppendText("[$ts] $msg`r`n")
    $tbLog.SelectionStart = $tbLog.TextLength
    $tbLog.ScrollToCaret()
    [System.Windows.Forms.Application]::DoEvents()
}

function Send-ModCommand([string]$Command) {
    try {
        Add-Content -LiteralPath $cmdFile -Value $Command -Encoding ASCII
        $true
    } catch {
        Log-Msg "Failed to send live command '$Command': $($_.Exception.Message)"
        $false
    }
}

function Get-LiveModStatus {
    if (-not (Test-Path -LiteralPath $statusJson)) { return $null }
    try {
        $raw = Get-Content -LiteralPath $statusJson -Raw -ErrorAction Stop
        if (-not $raw) { return $null }
        $obj = $raw | ConvertFrom-Json -ErrorAction Stop
        if (-not $obj.running) { return $null }
        $procId = [int]$obj.pid
        if ($procId -le 0) { return $null }
        $proc = Get-Process -Id $procId -ErrorAction SilentlyContinue
        if (-not $proc) { return $null }
        return $obj
    } catch {
        return $null
    }
}

function Refresh-LivePanel {
    if (Test-Path -LiteralPath $launchErrFile) {
        try {
            $errLines = Get-Content -LiteralPath $launchErrFile -ErrorAction SilentlyContinue
            Remove-Item -LiteralPath $launchErrFile -Force -ErrorAction SilentlyContinue
            if ($errLines) {
                Log-Msg '=== LAST LAUNCH ERROR ==='
                foreach ($el in $errLines) { Log-Msg "  $el" }
            }
        } catch {}
    }

    $st = Get-LiveModStatus
    $script:liveStatus = $st

    if ($null -eq $st) {
        $lblLiveConn.Text = 'GAME: Not running  —  Launch Online Co-op to see live players, ping, UPnP invite & controls.'
        $lblLiveConn.ForeColor = $colMuted
        $lblLiveStats.Text = "Configured: $(Sanitize-PlayerName $tbName.Text $defaultUser)  |  Mode: $(if ($cbRole.SelectedIndex -eq 1) { 'Join' } else { 'Host' })  |  HUD Badge: $(if ($chkHud.Checked) { 'ON' } else { 'OFF' })"
        $btnLiveNet.Text = 'Connect / Host Live'
        $btnLiveTp.Text = 'Teleport to Peer'
        foreach ($b in @($btnLiveNet, $btnLiveTp, $btnLiveCash, $btnLiveMenu, $btnLiveSave, $btnResync)) {
            $b.Enabled = $false
        }
        $script:lastLoggedPeer = ''
        return
    }

    $btnLiveNet.Enabled = $true
    $btnLiveMenu.Enabled = $true
    $btnResync.Enabled = [bool]$st.peer_connected
    # F9 in-game flips debug_overlay; mirror it here without writing it back.
    if ($null -ne $st.debug_overlay -and [bool]$st.debug_overlay -ne $chkDbgPanel.Checked) {
        $script:suppressDbgEvents = $true
        $chkDbgPanel.Checked = [bool]$st.debug_overlay
        $script:suppressDbgEvents = $false
    }
    $btnLiveNet.Text = if ($st.net_active) { 'Disconnect Live' } elseif ($st.role -eq 'host') { 'Start Hosting Live' } else { 'Connect Live' }

    if ($st.peer_connected) {
        $rttTxt = if ($null -ne $st.rtt_ms) { "$($st.rtt_ms) ms" } else { '...' }
        $spawnTxt = if ($st.p2_ped_spawned) { 'In-World' } else { 'Spawning' }
        $netTxt = if ($st.net) { "  |  jitter $($st.net.jitter_ms) ms, delay $($st.net.delay_ms) ms, guessed $($st.net.ext_pct)%" } else { '' }
        $lblLiveConn.Text = "LIVE  |  $($st.player_name) <-> $($st.peer_name) ($rttTxt)  |  P2: $spawnTxt$netTxt"
        $lblLiveConn.ForeColor = [System.Drawing.Color]::FromArgb(88, 236, 152)
        $btnLiveTp.Enabled = $true
        $btnLiveTp.Text = "TP to $($st.peer_name)"
        $btnLiveCash.Enabled = $true
        $btnLiveSave.Enabled = ($st.role -eq 'host')
        if ($script:lastLoggedPeer -ne $st.peer_name) {
            $script:lastLoggedPeer = $st.peer_name
            Log-Msg "[LIVE] Connected with $($st.peer_name) (RTT $rttTxt)!"
        }
    } elseif ($st.net_active) {
        $extra = if ($st.role -eq 'host') {
            if ($st.upnp_external) { "UPnP: $($st.upnp_external)" } else { "UDP $($st.listen_port)" }
        } else {
            "Target: $($st.host_addr)"
        }
        $lblLiveConn.Text = "IN-GAME ($($st.role.ToUpperInvariant()))  |  You: $($st.player_name)  |  $extra  |  Waiting..."
        $lblLiveConn.ForeColor = $colAmber
        $btnLiveTp.Enabled = $false
        $btnLiveTp.Text = 'Teleport to Peer'
        $btnLiveCash.Enabled = $false
        $btnLiveSave.Enabled = $false
        $script:lastLoggedPeer = ''
    } else {
        $lblLiveConn.Text = "IN-GAME (OFFLINE)  |  You: $($st.player_name)  |  Click 'Connect / Host Live' or press F5"
        $lblLiveConn.ForeColor = $colRed
        $btnLiveTp.Enabled = $false
        $btnLiveCash.Enabled = $false
        $btnLiveSave.Enabled = $false
        $script:lastLoggedPeer = ''
    }

    $p1Str = "$($st.player_name): $($st.p1_char) (`$$($st.p1_wallet)/B:`$$($st.p1_bank)) Car:$($st.p1_car)"
    $p2Str = if ($st.peer_connected) {
        $sv = if ($st.p2_saved_on_host) { ' [Saved]' } else { '' }
        "$($st.peer_name): $($st.p2_char) (`$$($st.p2_wallet)/B:`$$($st.p2_bank))$sv"
    } else {
        'Peer: offline'
    }
    $lblLiveStats.Text = "$p1Str   ||   $p2Str"

    if ($st.toast -and $st.toast -ne $script:lastLoggedToast) {
        $script:lastLoggedToast = $st.toast
        Log-Msg "[MOD] $($st.toast)"
    }
}

function Refresh-Status {
    $hasLarp = Test-Path -LiteralPath (Join-Path $binDir 'larp.exe')
    $hasDll  = Test-Path -LiteralPath (Join-Path $modsDir 'coop_mod.dll')
    $hasGame = $false
    $scarlettExePath = ''
    if (Test-Path -LiteralPath $gameDirFile) {
        $gd = (Get-Content -LiteralPath $gameDirFile -TotalCount 1).Trim()
        if ($gd) {
            $cand = Join-Path $gd 'game_scarlett_master.exe'
            if (Test-Path -LiteralPath $cand) {
                $hasGame = $true
                $scarlettExePath = $cand
            }
        }
    }
    $hasCoopSave = Test-Path -LiteralPath (Join-Multi @($Root, 'data-coop', '7952987A', 'saves'))
    $larpTag = Get-Val (Read-SimpleIni $updatesIni) 'larp_installed' ''
    $sLarp = if ($script:larpDl) { "larp: updating to $($script:larpDl.Rel.Tag) ($(Get-LarpDownloadPercent)%)" }
             elseif ($hasLarp -and $larpTag) { "larp: $larpTag" } elseif ($hasLarp) { 'larp.exe: OK' } else { 'larp.exe: AUTO-INSTALL' }
    $sMod  = if ($hasDll)  { 'coop_mod.dll: OK' } else { 'coop_mod.dll: AUTO-INSTALL' }
    $sGame = if ($hasGame) { 'Scarlett EXE: OK' } else { 'Scarlett EXE: NOT SET' }
    $sSave = if ($hasCoopSave) { 'Co-op Save: OK' } else { 'Co-op Save: auto-clone' }
    $lblStatusBar.Text = "$sLarp   |   $sMod   |   $sGame   |   $sSave"
    $lblHeaderPlayer.Text = "Player: $(Sanitize-PlayerName $tbName.Text $defaultUser)"
    if ($hasGame) {
        $tbScarlett.Text = $scarlettExePath
    } else {
        $tbScarlett.Text = '(Not set — click Auto-Find EXE or Browse EXE)'
    }
}

function Save-AllSettings([switch]$SyncLive) {
    $roleVal  = if ($cbRole.SelectedIndex -eq 1) { 'join' } else { 'host' }
    $upnpVal  = if ($chkUpnp.Checked) { 'on' } else { 'off' }
    $hudVal   = if ($chkHud.Checked) { 'on' } else { 'off' }
    $autoVal  = if ($chkAutoConn.Checked) { 'on' } else { 'off' }
    $dbgVal   = if ($chkDbgPanel.Checked) { 'on' } else { 'off' }
    $syncVal  = if ($chkHostSync.Checked) { 'on' } else { 'off' }
    $levelVal = if ($chkDbgLog.Checked) { 'debug' } else { 'info' }
    $fpsVal   = $fpsMap[$cbFps.SelectedIndex]
    $conVal   = if ($cbConsole.SelectedIndex -eq 1) { 's' } else { 'x' }
    $modeVal  = if ($rbSp.Checked) { 'sp' } else { 'coop' }
    $chanVal  = $chanKeys[$cbChan.SelectedIndex]
    $cleanName = Sanitize-PlayerName $tbName.Text $(if ($roleVal -eq 'join') { $defaultUser } else { 'Host' })
    $tbName.Text = $cleanName
    $lblHeaderPlayer.Text = "Player: $cleanName"

    # options.ini (create neutral defaults if missing; preserve wave_lanes/heap_first_lane if present)
    if (-not (Test-Path -LiteralPath $optionsIni)) {
        $defOpt = @(
            "frame_rate = $fpsVal",
            'stream_budget = default',
            'wave_lanes = default',
            'darner_mouse = off',
            'fsr_fg_version = default',
            'gpu_debug = off',
            'heap_first_lane = default'
        )
        Set-Content -LiteralPath $optionsIni -Value $defOpt -Encoding ASCII
    } else {
        Write-KeyValuesPreserving $optionsIni @{ frame_rate = $fpsVal }
    }

    # mods\coop.ini
    $coopBody = @"
; larp 2-Player Free-Roam Co-op configuration
; Press F5 in-game to open the Co-op Menu.

[coop]
role = $roleVal
host = $($tbHost.Text.Trim())
listen_port = 27960
token = $($tbToken.Text.Trim())
upnp = $upnpVal
auto_connect = $autoVal
show_hud_badge = $hudVal
debug_overlay = $dbgVal
sync_host_save = $syncVal
player_name = $cleanName
log_level = $levelVal
"@
    Set-Content -LiteralPath $coopIni -Value $coopBody -Encoding ASCII
    Save-UpdatePrefs

    # mod-source.ini
    $srcBody = @"
; Auto-download sources for Play-GTA6.cmd
[sources]
larp_channel = $chanVal
gdrive_mod_url = $($tbDrive.Text.Trim())
"@
    Set-Content -LiteralPath $sourceIni -Value $srcBody -Encoding ASCII

    # launcher-state.ini
    Set-Content -LiteralPath $stateIni -Value @("mode = $modeVal", "console = $conVal") -Encoding ASCII

    if ($SyncLive -and (Get-LiveModStatus)) {
        if (Send-ModCommand 'reload_config') {
            Log-Msg "Pushed settings live to running GTA VI (Player Name='$cleanName', Role=$roleVal, HUD=$hudVal)!"
        }
    }
}

function Set-ScarlettExePath([string]$PathOrDir, [switch]$VerifyHash) {
    if (-not $PathOrDir) { return $false }
    $p = $PathOrDir.Trim().Trim('"')
    $gameDir = $null
    $exePath = $null
    if (Test-Path -LiteralPath $p -PathType Leaf) {
        if ([System.IO.Path]::GetFileName($p) -ieq 'game_scarlett_master.exe') {
            $exePath = $p
            $gameDir = Split-Path -Parent $p
        } else {
            return $false
        }
    } elseif (Test-Path -LiteralPath $p -PathType Container) {
        $cand = Join-Path $p 'game_scarlett_master.exe'
        if (Test-Path -LiteralPath $cand -PathType Leaf) {
            $exePath = $cand
            $gameDir = $p
        } else {
            return $false
        }
    } else {
        return $false
    }

    [System.IO.File]::WriteAllText($gameDirFile, $gameDir, [System.Text.UTF8Encoding]::new($false))
    $tbScarlett.Text = $exePath
    Log-Msg "Linked Scarlett EXE: $exePath"
    if ($VerifyHash) {
        $lblScarlettBadge.Text = 'Verifying v1.0.2.1 SHA-256...'
        $lblScarlettBadge.ForeColor = $colAmber
        [System.Windows.Forms.Application]::DoEvents()
        $hash = (Get-FileHash -LiteralPath $exePath -Algorithm SHA256).Hash
        if ($hash -eq $EXPECTED_SHA256) {
            $lblScarlettBadge.Text = 'VERIFIED: Xbox Series v1.0.2.1'
            $lblScarlettBadge.ForeColor = [System.Drawing.Color]::FromArgb(88, 236, 152)
            Log-Msg "Scarlett EXE VERIFIED: Xbox Series master v1.0.2.1 ($($hash.Substring(0,16)))"
        } else {
            $lblScarlettBadge.Text = 'HASH MISMATCH (need v1.0.2.1!)'
            $lblScarlettBadge.ForeColor = $colRed
            Log-Msg "WARNING: game_scarlett_master.exe SHA-256 MISMATCH!"
            Log-Msg "  Found:    $hash"
            Log-Msg "  Expected: $EXPECTED_SHA256 (GTA VI Xbox Series v1.0.2.1)"
            Log-Msg '  larp.exe & coop_mod.dll require the exact unmodified v1.0.2.1 build!'
        }
    } else {
        $lblScarlettBadge.Text = 'Scarlett EXE linked (ready for larp)'
        $lblScarlettBadge.ForeColor = $colCyan
    }
    Refresh-Status
    $true
}

function Find-ScarlettExeAuto {
    Log-Msg 'Scanning drives & common folders for game_scarlett_master.exe...'
    $skipNames = @('Windows', 'ProgramData', '$Recycle.Bin', 'System Volume Information', 'Recovery', 'PerfLogs', 'MSOCache', 'Intel', 'AMD', 'NVIDIA', 'AppData', 'node_modules', '.git', 'cache')
    $candidates = [System.Collections.Generic.List[string]]::new()

    # Check direct high-probability spots first (instant!)
    $quickRoots = [System.Collections.Generic.List[string]]::new()
    $quickRoots.Add($Root)
    $parentDir = Split-Path -Parent $Root
    if ($parentDir) { $quickRoots.Add($parentDir) }
    $quickRoots.Add([Environment]::GetFolderPath('Desktop'))
    $quickRoots.Add((Join-Path $env:USERPROFILE 'Downloads'))
    foreach ($drv in [System.IO.DriveInfo]::GetDrives()) {
        if ($drv.IsReady -and ($drv.DriveType -in @([System.IO.DriveType]::Fixed, [System.IO.DriveType]::Removable))) {
            $quickRoots.Add($drv.RootDirectory.FullName)
        }
    }

    $visited = @{}
    foreach ($base in $quickRoots) {
        if (-not $base -or -not (Test-Path -LiteralPath $base)) { continue }
        $norm = $base.TrimEnd('\')
        if ($visited.ContainsKey($norm.ToLowerInvariant())) { continue }
        $visited[$norm.ToLowerInvariant()] = $true

        $direct = Join-Path $base 'game_scarlett_master.exe'
        if (Test-Path -LiteralPath $direct -PathType Leaf) {
            $candidates.Add($direct)
            break
        }
        # Depth 1 & Depth 2 search (catches C:\GTA6...\, D:\Games\GTA6...\, C:\Users\...\Desktop\GTA6...\)
        try {
            $d1 = [System.IO.Directory]::GetDirectories($base)
            foreach ($dir1 in $d1) {
                $n1 = [System.IO.Path]::GetFileName($dir1)
                if ($skipNames -contains $n1) { continue }
                $c1 = Join-Path $dir1 'game_scarlett_master.exe'
                if (Test-Path -LiteralPath $c1 -PathType Leaf) {
                    $candidates.Add($c1)
                    break
                }
                if ($n1 -match 'GTA|Game|Xbox|Scarlett|Cyber|Play|Desktop|Download|Program|Steam|larp') {
                    try {
                        foreach ($dir2 in [System.IO.Directory]::GetDirectories($dir1)) {
                            $c2 = Join-Path $dir2 'game_scarlett_master.exe'
                            if (Test-Path -LiteralPath $c2 -PathType Leaf) {
                                $candidates.Add($c2)
                                break
                            }
                        }
                    } catch {}
                }
                if ($candidates.Count -gt 0) { break }
            }
        } catch {}
        if ($candidates.Count -gt 0) { break }
    }

    if ($candidates.Count -gt 0) {
        $found = $candidates[0]
        Log-Msg "AUTO-FOUND Scarlett EXE: $found"
        return (Set-ScarlettExePath $found -VerifyHash)
    }
    Log-Msg '[INFO] Could not auto-locate game_scarlett_master.exe — click "Browse EXE..." or drag & drop it onto the launcher.'
    $false
}

function Prompt-GameDir {
    $dlg = New-Object System.Windows.Forms.OpenFileDialog
    $dlg.Title = 'Select game_scarlett_master.exe (GTA VI Xbox Series v1.0.2.1)'
    $dlg.Filter = 'GTA VI Scarlett Executable (game_scarlett_master.exe)|game_scarlett_master.exe|All Executables (*.exe)|*.exe'
    $dlg.FileName = 'game_scarlett_master.exe'
    if (Test-Path -LiteralPath $gameDirFile) {
        $curDir = (Get-Content -LiteralPath $gameDirFile -TotalCount 1).Trim()
        if ($curDir -and (Test-Path -LiteralPath $curDir)) { $dlg.InitialDirectory = $curDir }
    }
    if ($dlg.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { return $false }
    $chosen = $dlg.FileName
    if (-not (Set-ScarlettExePath $chosen -VerifyHash)) {
        Log-Msg "ERROR: Please pick game_scarlett_master.exe (got: $chosen)"
        [System.Windows.Forms.MessageBox]::Show("Please select game_scarlett_master.exe.`r`nSelected: $chosen", 'GTA VI Launcher') | Out-Null
        return $false
    }
    $true
}

# --- larp (the game runtime) from GitHub ---
# "Auto" follows iceboerg00/larp-amd: the build the co-op mod is developed and tested on; its
# README says it runs on NVIDIA and AMD cards. The other channels stay for anyone who picks them.
$LARP_REPOS = @{ 'amd-iceboerg' = 'iceboerg00/larp-amd'; 'nvidia' = 'gamingwithhomie/larp'; 'amd-official' = 'gamingwithhomie/larp' }
$script:larpTask = $null
$script:larpClient = $null
$script:larpChan = ''
$script:larpDl = $null

function Get-LarpChannel {
    $chan = $chanKeys[$cbChan.SelectedIndex]
    if ($chan -eq 'auto') { return 'amd-iceboerg' }
    $chan
}

function Get-LarpReleasesApi([string]$Chan) {
    # LARP_COOP_LARP_API may point at another URL or a local JSON file (used for testing).
    if ($env:LARP_COOP_LARP_API) { return $env:LARP_COOP_LARP_API }
    "https://api.github.com/repos/$($LARP_REPOS[$Chan])/releases?per_page=15"
}

function ConvertTo-UtcTime($Value) {
    if ($Value -is [datetime]) { return $Value.ToUniversalTime() }
    $t = [datetime]::MinValue
    $styles = [Globalization.DateTimeStyles]::AdjustToUniversal -bor [Globalization.DateTimeStyles]::AssumeUniversal
    if ([datetime]::TryParse([string]$Value, [Globalization.CultureInfo]::InvariantCulture, $styles, [ref]$t)) { return $t }
    [datetime]::MinValue
}

# The newest published release (no drafts, no pre-releases) of the channel that has a Windows zip.
function Select-LarpRelease($Rels, [string]$Chan, [bool]$HasExisting) {
    $best = $null
    foreach ($r in @($Rels)) {
        if ($r.draft -or $r.prerelease) { continue }
        $assets = @($r.assets)
        if ($Chan -eq 'amd-iceboerg') {
            $a = $assets | Where-Object { $_.name -match '\.zip$' } | Select-Object -First 1
        } else {
            $gpuPat = if ($Chan -eq 'amd-official') { 'windows-amd' } else { 'windows-nvidia' }
            $kindPat = if ($HasExisting) { 'UPDATE\.zip$' } else { 'FULL\.zip$' }
            $a = $assets | Where-Object { $_.name -match $gpuPat -and $_.name -match $kindPat } | Select-Object -First 1
            if (-not $a) { $a = $assets | Where-Object { $_.name -match $gpuPat -and $_.name -match 'FULL\.zip$' } | Select-Object -First 1 }
        }
        if (-not $a) { continue }
        $pub = ConvertTo-UtcTime $r.published_at
        if (-not $best -or $pub -gt $best.Published) {
            $best = [pscustomobject]@{
                Tag = [string]$r.tag_name; Published = $pub; Page = [string]$r.html_url; Repo = $LARP_REPOS[$Chan]
                Asset = [pscustomobject]@{ Name = [string]$a.name; Size = [long]$a.size; Url = [string]$a.browser_download_url }
            }
        }
    }
    $best
}

function Test-LarpHasRuntime {
    (Test-Path -LiteralPath (Join-Path $binDir 'larp.exe')) -and (Test-Path -LiteralPath (Join-Path $binDir 'SDL3.dll'))
}

# Is $Rel newer than the larp in bin\? The updater records what it installed; for a larp put in
# by hand (or by an older launcher) larp.exe's own date is compared with the release date.
function Test-LarpUpdateNeeded($Rel) {
    $exe = Join-Path $binDir 'larp.exe'
    if (-not (Test-Path -LiteralPath $exe)) { return $true }
    $cfg = Read-SimpleIni $updatesIni
    $inst = Get-Val $cfg 'larp_installed' ''
    if ($inst) {
        # Another channel picked on the Install page: install its build.
        $instRepo = Get-Val $cfg 'larp_installed_repo' ''
        if ($instRepo -and $instRepo -ne $Rel.Repo) { return $true }
        if ($inst -eq $Rel.Tag) { return $false }
        $instPub = ConvertTo-UtcTime (Get-Val $cfg 'larp_installed_published' '')
        return ($Rel.Published -gt $instPub)
    }
    $exeTime = (Get-Item -LiteralPath $exe).LastWriteTimeUtc
    if ($Rel.Published -gt $exeTime.AddHours(2)) { return $true }
    Set-UpdateKeys @{ larp_installed = $Rel.Tag; larp_installed_published = $Rel.Published.ToString('s'); larp_installed_repo = $Rel.Repo }
    $false
}

# Saves every runtime file the new larp replaces (bin\...), in the same form as the co-op
# backups, so "Roll Back Last Update" and the folder's RESTORE.cmd bring the old larp back.
function New-LarpBackup([string]$SrcBinDir, [string]$Tag) {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss-fff'
    $dir = Join-Path $backupsDir "before-larp-$Tag-$stamp"
    New-Item -ItemType Directory -Force $dir | Out-Null
    $rels = New-Object System.Collections.Generic.List[string]
    $srcFull = (Get-Item -LiteralPath $SrcBinDir).FullName.TrimEnd('\')
    foreach ($f in Get-ChildItem -LiteralPath $SrcBinDir -Recurse -File) {
        $rel = 'bin\' + $f.FullName.Substring($srcFull.Length + 1)
        if (Test-Path -LiteralPath (Join-Path $Root $rel)) { $rels.Add($rel) }
    }
    $shaderDst = Join-Path $binDir 'shader-replace'
    if ((Test-Path -LiteralPath (Join-Path $SrcBinDir 'shader-replace')) -and (Test-Path -LiteralPath $shaderDst)) {
        foreach ($f in Get-ChildItem -LiteralPath $shaderDst -Recurse -File) {
            $rel = 'bin\' + $f.FullName.Substring($binDir.TrimEnd('\').Length + 1)
            if (-not $rels.Contains($rel)) { $rels.Add($rel) }
        }
    }
    foreach ($rel in @('BUILD.txt', 'README.txt', 'launcher-updates.ini')) {
        if (Test-Path -LiteralPath (Join-Path $Root $rel)) { $rels.Add($rel) }
    }
    foreach ($rel in $rels) {
        $dst = Join-Path $dir $rel
        New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
        Copy-Item -LiteralPath (Join-Path $Root $rel) -Destination $dst -Force
    }
    $was = Get-Val (Read-SimpleIni $updatesIni) 'larp_installed' 'unknown'
    Set-Content -LiteralPath (Join-Path $dir 'backup.ini') -Encoding ASCII -Value @(
        "reason = larp $Tag", "created = $(Get-Date -Format s)", "edition = larp $was", 'launcher_exe = ')
    Set-Content -LiteralPath (Join-Path $dir 'files.txt') -Value $rels -Encoding ASCII
    $cmd = @('@echo off', 'rem Puts back the larp files saved in this folder. Close the game first.', 'cd /d "%~dp0"')
    foreach ($rel in $rels) { $cmd += "copy /y `"$rel`" `"..\..\$rel`" >nul" }
    $cmd += @('echo Restored. Start the launcher again.', 'pause')
    Set-Content -LiteralPath (Join-Path $dir 'RESTORE.cmd') -Value $cmd -Encoding ASCII
    # A larp backup is large: keep the 2 newest.
    Get-ChildItem -LiteralPath $backupsDir -Directory -Filter 'before-larp-*' |
        Sort-Object CreationTime -Descending | Select-Object -Skip 2 |
        ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force -ErrorAction SilentlyContinue }
    Log-Msg "Backup saved: backups\$(Split-Path -Leaf $dir)  ($($rels.Count) files)"
    $dir
}

# Installs a downloaded larp release zip into bin\ (saves, cache, options.ini and mods are kept).
function Install-LarpZip($Rel, [string]$Zip) {
    if (Get-Process -Name 'larp' -ErrorAction SilentlyContinue) {
        throw 'GTA VI is running. larp is updated the next time the launcher starts with the game closed.'
    }
    $len = (Get-Item -LiteralPath $Zip).Length
    if ($Rel.Asset.Size -gt 0 -and $len -ne $Rel.Asset.Size) { throw "the download is incomplete ($len of $($Rel.Asset.Size) bytes)." }
    if (-not (Test-FileMagic $Zip ([byte[]](0x50, 0x4B)))) { throw 'the download is not a ZIP file.' }
    $extDir = Join-Path (Split-Path -Parent $Zip) 'extract'
    New-Item -ItemType Directory -Force $extDir | Out-Null
    Log-Msg "Extracting larp $($Rel.Tag) (saves, cache, options.ini and mods are kept)..."
    # ZipFile is many times faster than Expand-Archive on a 120 MB zip (and refuses paths outside extDir).
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::ExtractToDirectory($Zip, $extDir)

    $larpExeFound = Get-ChildItem -LiteralPath $extDir -Recurse -Filter 'larp.exe' | Select-Object -First 1
    if (-not $larpExeFound) { throw 'the zip has no larp.exe - nothing was changed.' }
    $srcBinDir = $larpExeFound.Directory.FullName
    $srcRoot   = if ($larpExeFound.Directory.Name -ieq 'bin') { $larpExeFound.Directory.Parent.FullName } else { $srcBinDir }

    $null = New-LarpBackup $srcBinDir $Rel.Tag
    if ($srcBinDir -ne $srcRoot) {
        $srcShaderRep = Join-Path $srcBinDir 'shader-replace'
        $dstShaderRep = Join-Path $binDir 'shader-replace'
        if ((Test-Path -LiteralPath $srcShaderRep) -and (Test-Path -LiteralPath $dstShaderRep)) {
            Remove-Item -LiteralPath $dstShaderRep -Recurse -Force -ErrorAction SilentlyContinue
        }
        Copy-Item -Path (Join-Path $srcBinDir '*') -Destination $binDir -Recurse -Force
    } else {
        Copy-Item -LiteralPath $larpExeFound.FullName -Destination (Join-Path $binDir 'larp.exe') -Force
    }
    foreach ($meta in @('BUILD.txt', 'README.txt')) {
        $mSrc = Join-Path $srcRoot $meta
        if (Test-Path -LiteralPath $mSrc) { Copy-Item -LiteralPath $mSrc -Destination (Join-Path $Root $meta) -Force }
    }
    Set-UpdateKeys @{ larp_installed = $Rel.Tag; larp_installed_published = $Rel.Published.ToString('s'); larp_installed_repo = $Rel.Repo }
    Log-Msg "SUCCESS: larp updated to $($Rel.Tag) ($($Rel.Asset.Name)). 'Roll back last update' brings the old larp back."
}

# Manual "Update larp (GitHub)" and first-time installs: waits for the download.
function Install-LarpFromGitHub([switch]$ForceFull) {
    Save-AllSettings
    if ($script:larpDl) { Log-Msg 'larp is already being updated in the background.'; return }
    $chan = Get-LarpChannel
    $hasExisting = (Test-LarpHasRuntime) -and (-not $ForceFull)
    Log-Msg "Fetching the latest larp release from $($LARP_REPOS[$chan]) (mode=$(if ($hasExisting) { 'UPDATE' } else { 'FULL' }))..."
    $api = Get-LarpReleasesApi $chan
    $rels = if ($api -match '^https?://') {
        Invoke-RestMethod -Uri $api -Headers @{ 'User-Agent' = 'larp-coop-launcher/4'; 'Accept' = 'application/vnd.github+json' }
    } else { Get-Content -LiteralPath $api -Raw | ConvertFrom-Json }
    $rel = Select-LarpRelease $rels $chan $hasExisting
    if (-not $rel) { throw "Could not find a Windows zip release on GitHub for channel '$chan'." }
    Log-Msg "Found larp $($rel.Tag) -> $($rel.Asset.Name) ($([Math]::Round($rel.Asset.Size / 1MB, 1)) MB). Downloading..."
    $tmp = Join-Path $env:TEMP ('larp-gh-' + [guid]::NewGuid().ToString('n'))
    New-Item -ItemType Directory -Force $tmp | Out-Null
    try {
        $zip = Join-Path $tmp $rel.Asset.Name
        $null = Get-ReleaseAsset $rel.Asset $zip
        Install-LarpZip $rel $zip
    } finally {
        Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    }
    Refresh-Status
}

# Start-up check (in the background, the window never waits for GitHub).
function Start-LarpCheck {
    if ($script:larpTask -or $script:larpDl) { return }
    $script:larpChan = Get-LarpChannel
    $api = Get-LarpReleasesApi $script:larpChan
    if ($api -notmatch '^https?://') {
        try { Complete-LarpCheck (Get-Content -LiteralPath $api -Raw) }
        catch { Log-Msg "larp update check failed: $($_.Exception.Message)" }
        return
    }
    try {
        Add-Type -AssemblyName System.Net.Http
        $c = New-Object System.Net.Http.HttpClient
        $c.Timeout = [TimeSpan]::FromSeconds(15)
        $c.DefaultRequestHeaders.UserAgent.ParseAdd('larp-coop-launcher/4')
        $c.DefaultRequestHeaders.Accept.ParseAdd('application/vnd.github+json')
        $script:larpClient = $c
        $script:larpTask = $c.GetStringAsync($api)
    } catch {
        Log-Msg "larp update check failed: $($_.Exception.Message)"
    }
}

function Complete-LarpCheck([string]$Json) {
    $rel = Select-LarpRelease ($Json | ConvertFrom-Json) $script:larpChan (Test-LarpHasRuntime)
    if (-not $rel) { Log-Msg "larp: no release with a Windows zip on $($LARP_REPOS[$script:larpChan])."; return }
    Set-UpdateKeys @{ larp_latest_seen = $rel.Tag }
    if (-not (Test-LarpUpdateNeeded $rel)) {
        Log-Msg "larp is up to date ($(Get-Val (Read-SimpleIni $updatesIni) 'larp_installed' $rel.Tag), $($LARP_REPOS[$script:larpChan]))."
        Refresh-Status
        return
    }
    Log-Msg "larp update available: $($rel.Tag) from $($LARP_REPOS[$script:larpChan]) ($([Math]::Round($rel.Asset.Size / 1MB)) MB)."
    if (-not $chkLarpAuto.Checked) { Log-Msg "  'Update larp (GitHub)' on the Install page installs it."; return }
    if (Get-Process -Name 'larp' -ErrorAction SilentlyContinue) { Log-Msg '  It is installed the next time the launcher starts with GTA VI closed.'; return }
    Start-LarpDownload $rel
}

function Start-LarpDownload($Rel) {
    $tmp = Join-Path $env:TEMP ('larp-gh-' + [guid]::NewGuid().ToString('n'))
    New-Item -ItemType Directory -Force $tmp | Out-Null
    $zip = Join-Path $tmp $Rel.Asset.Name
    Log-Msg "Downloading larp $($Rel.Tag) in the background ($([Math]::Round($Rel.Asset.Size / 1MB, 1)) MB). Play waits until it is installed."
    $wc = New-Object System.Net.WebClient
    $wc.Headers.Add('User-Agent', 'larp-coop-launcher/4')
    if ($Rel.Asset.Url -match '^https?://') {
        $task = $wc.DownloadFileTaskAsync($Rel.Asset.Url, $zip)
    } else {
        Copy-Item -LiteralPath $Rel.Asset.Url -Destination $zip -Force   # local file (testing)
        $task = [System.Threading.Tasks.Task]::CompletedTask
    }
    $script:larpDl = [pscustomobject]@{ Client = $wc; Task = $task; Rel = $Rel; Zip = $zip; Tmp = $tmp }
    Refresh-Status
}

function Get-LarpDownloadPercent {
    $d = $script:larpDl
    if (-not $d -or $d.Rel.Asset.Size -le 0 -or -not (Test-Path -LiteralPath $d.Zip)) { return 0 }
    [int][Math]::Min(100, 100 * (Get-Item -LiteralPath $d.Zip).Length / $d.Rel.Asset.Size)
}

# Called from the 1 s timer.
function Poll-LarpUpdate {
    if ($script:larpTask -and $script:larpTask.IsCompleted) {
        $t = $script:larpTask
        $script:larpTask = $null
        try {
            if ($t.IsFaulted -or $t.IsCanceled) { Log-Msg 'larp update check failed: GitHub did not answer.' }
            else { Complete-LarpCheck $t.Result }
        } catch {
            Log-Msg "larp update check failed: $($_.Exception.Message)"
        } finally {
            if ($script:larpClient) { $script:larpClient.Dispose(); $script:larpClient = $null }
        }
    }
    $d = $script:larpDl
    if (-not $d) { return }
    if (-not $d.Task.IsCompleted) {
        # Only the larp part of the status bar, so nothing the user is typing gets reset.
        $lblStatusBar.Text = $lblStatusBar.Text -replace '^[^|]*', "larp: updating to $($d.Rel.Tag) ($(Get-LarpDownloadPercent)%)   "
        return
    }
    $script:larpDl = $null
    try {
        if ($d.Task.IsFaulted -or $d.Task.IsCanceled) { throw 'the download failed.' }
        Install-LarpZip $d.Rel $d.Zip
    } catch {
        Log-Msg "larp update not installed: $($_.Exception.Message) The current larp is unchanged."
    } finally {
        $d.Client.Dispose()
        Remove-Item -LiteralPath $d.Tmp -Recurse -Force -ErrorAction SilentlyContinue
        Refresh-Status
    }
}

function Download-DriveZip([string]$FileId, [string]$OutFile) {
    $candidates = @(
        "https://drive.usercontent.google.com/download?id=$FileId&export=download&confirm=t",
        "https://drive.google.com/uc?export=download&confirm=t&id=$FileId"
    )
    $headers = @{ 'User-Agent' = 'larp-coop-launcher/3.1' }
    foreach ($u in $candidates) {
        try {
            $sess = New-Object Microsoft.PowerShell.Commands.WebRequestSession
            Invoke-WebRequest -Uri $u -OutFile $OutFile -Headers $headers -WebSession $sess -UseBasicParsing -MaximumRedirection 10
            $bytes = [System.IO.File]::ReadAllBytes($OutFile)
            if ($bytes.Length -ge 64 -and $bytes[0] -eq 0x50 -and $bytes[1] -eq 0x4B) {
                return $bytes.Length
            }
            # Handle Google Drive HTML interstitial confirmation form if returned
            $html = [System.Text.Encoding]::UTF8.GetString($bytes)
            if ($html -match 'name="confirm"\s+value="([^"]+)"' -and $html -match 'name="uuid"\s+value="([^"]+)"') {
                $confUrl = "https://drive.usercontent.google.com/download?id=$FileId&export=download&confirm=$($Matches[1])&uuid=$($Matches[2])"
                Invoke-WebRequest -Uri $confUrl -OutFile $OutFile -Headers $headers -WebSession $sess -UseBasicParsing -MaximumRedirection 10
                $bytes2 = [System.IO.File]::ReadAllBytes($OutFile)
                if ($bytes2.Length -ge 64 -and $bytes2[0] -eq 0x50 -and $bytes2[1] -eq 0x4B) {
                    return $bytes2.Length
                }
            }
        } catch {
            # Try next candidate
        }
    }
    throw 'Google Drive did not return a valid ZIP file. Verify internet access and that the file is shared as "Anyone with the link -> Viewer"!'
}

# --- Mod pack install (shared by the Google Drive update and the GitHub release update) ---
# Copies the files from an extracted pack into place. Returns $true if bin\gta6-launcher.ps1 changed.
function Install-ModPackFiles([string]$extDir, [switch]$ApplyHostSaveToCoop) {
    # Always update mods\coop_mod.dll; keep user's mods\coop.ini if it already exists
    $dllFound = Get-ChildItem -LiteralPath $extDir -Recurse -Filter 'coop_mod.dll' | Select-Object -First 1
    if ($dllFound) {
        Copy-Item -LiteralPath $dllFound.FullName -Destination (Join-Path $modsDir 'coop_mod.dll') -Force
        Log-Msg '  Installed mods\coop_mod.dll'
    }
    $iniFound = Get-ChildItem -LiteralPath $extDir -Recurse -Filter 'coop.ini' | Select-Object -First 1
    if ($iniFound -and -not (Test-Path -LiteralPath $coopIni)) {
        Copy-Item -LiteralPath $iniFound.FullName -Destination $coopIni -Force
    }

    # Install coop-bot.exe into tools\
    $botFound = Get-ChildItem -LiteralPath $extDir -Recurse -Filter 'coop-bot.exe' | Select-Object -First 1
    if ($botFound) {
        New-Item -ItemType Directory -Force $toolsDir | Out-Null
        Copy-Item -LiteralPath $botFound.FullName -Destination (Join-Path $toolsDir 'coop-bot.exe') -Force
        Log-Msg '  Installed tools\coop-bot.exe'
    }

    # Install updated co-op scripts & launcher self-update into bin\
    $launcherUpdated = $false
    foreach ($psName in @('launch-coop.ps1', 'clone-save.ps1', 'cleanup-larp-folder.ps1', 'build-release-packs.ps1', 'gta6-launcher.ps1')) {
        $f = Get-ChildItem -LiteralPath $extDir -Recurse -Filter $psName | Select-Object -First 1
        if ($f) {
            $dst = Join-Path $binDir $psName
            if ($psName -eq 'gta6-launcher.ps1' -and (Test-Path -LiteralPath $dst)) {
                $hOld = (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash
                $hNew = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash
                if ($hOld -ne $hNew) { $launcherUpdated = $true }
            }
            Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
            Log-Msg "  Updated bin\$psName"
        }
    }
    $cmdFound = Get-ChildItem -LiteralPath $extDir -Recurse -Filter 'Play-GTA6.cmd' | Select-Object -First 1
    if ($cmdFound) {
        Copy-Item -LiteralPath $cmdFound.FullName -Destination (Join-Path $Root 'Play-GTA6.cmd') -Force
    }
    # Install bundled Host Story Save (tools\host-save\7952987A\saves\) so Joiners share Host's story progression!
    $hostSaveExtracted = Join-Multi @($extDir, 'host-save', '7952987A', 'saves')
    if (Test-Path -LiteralPath $hostSaveExtracted) {
        $toolsHostSave = Join-Multi @($toolsDir, 'host-save', '7952987A', 'saves')
        New-Item -ItemType Directory -Force $toolsHostSave | Out-Null
        Copy-Item -Path (Join-Path $hostSaveExtracted '*') -Destination $toolsHostSave -Recurse -Force
        Log-Msg '  Installed bundled Host Story Save (tools\host-save\)'

        $coopSavesDst = Join-Multi @($Root, 'data-coop', '7952987A', 'saves')
        $isJoinRole = ($cbRole.SelectedIndex -eq 1)
        # Seed an empty co-op profile; only overwrite a Joiner's saves when asked (Drive update).
        if (-not (Test-Path -LiteralPath $coopSavesDst) -or ($ApplyHostSaveToCoop -and $isJoinRole)) {
            New-Item -ItemType Directory -Force $coopSavesDst | Out-Null
            Copy-Item -Path (Join-Path $toolsHostSave '*') -Destination $coopSavesDst -Recurse -Force
            Log-Msg '  Applied Host Story Save to data-coop\ (Lucia & Host story unlocks ready!)'
        }
    }
    $launcherUpdated
}

# --- Backups & roll back (fail-safe for updates) ---
$installTracked = @(
    'mods\coop_mod.dll', 'mods\coop.ini', 'tools\coop-bot.exe',
    'bin\gta6-launcher.ps1', 'bin\launch-coop.ps1', 'bin\clone-save.ps1',
    'bin\cleanup-larp-folder.ps1', 'bin\build-release-packs.ps1', 'bin\.launcher-embedded-stamp',
    'Play-GTA6.cmd', 'launcher-updates.ini'
)

function Get-InstalledEdition {
    # The newer of: the release last installed by the updater, and this launcher's own edition
    # (a launcher put in by hand must not offer its own release again as an update).
    $fromIni = Get-Val (Read-SimpleIni $updatesIni) 'installed' ''
    if (-not $fromIni) { return $LAUNCHER_EDITION }
    $vIni = ConvertTo-ReleaseVersion $fromIni
    $vOwn = ConvertTo-ReleaseVersion $LAUNCHER_EDITION
    if ($vIni -and $vOwn -and $vOwn -gt $vIni) { return $LAUNCHER_EDITION }
    $fromIni
}

function Set-UpdateKeys([hashtable]$Values) {
    Write-KeyValuesPreserving $updatesIni $Values
    $script:updCfg = Read-SimpleIni $updatesIni
}

function Save-UpdatePrefs {
    Set-UpdateKeys @{
        auto_check   = $(if ($chkUpdAuto.Checked) { 'on' } else { 'off' })
        auto_install = $(if ($chkUpdAutoInstall.Checked) { 'on' } else { 'off' })
        larp_auto_update = $(if ($chkLarpAuto.Checked) { 'on' } else { 'off' })
    }
}

function New-InstallBackup([string]$Reason) {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss-fff'
    $dir = Join-Path $backupsDir "before-$Reason-$stamp"
    New-Item -ItemType Directory -Force $dir | Out-Null
    $files = @($installTracked | Where-Object { Test-Path -LiteralPath (Join-Path $Root $_) })
    foreach ($rel in $files) {
        $dst = Join-Path $dir $rel
        New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
        Copy-Item -LiteralPath (Join-Path $Root $rel) -Destination $dst -Force
    }
    $exeNote = ''
    if ($launcherExe -and (Test-Path -LiteralPath $launcherExe)) {
        Copy-Item -LiteralPath $launcherExe -Destination (Join-Path $dir 'launcher.exe') -Force
        $exeNote = $launcherExe
    }
    Set-Content -LiteralPath (Join-Path $dir 'backup.ini') -Encoding ASCII -Value @(
        "reason = $Reason", "created = $(Get-Date -Format s)",
        "edition = $(Get-InstalledEdition)", "launcher_exe = $exeNote")
    Set-Content -LiteralPath (Join-Path $dir 'files.txt') -Value $files -Encoding ASCII
    # RESTORE.cmd still works if a newer launcher no longer has the Roll Back button.
    $cmd = @('@echo off', 'rem Puts back the co-op files saved in this folder. Close the game first.', 'cd /d "%~dp0"')
    foreach ($rel in $files) { $cmd += "copy /y `"$rel`" `"..\..\$rel`" >nul" }
    if ($exeNote) { $cmd += "copy /y `"launcher.exe`" `"$exeNote`" >nul" }
    $cmd += @('echo Restored. Start the launcher again.', 'pause')
    Set-Content -LiteralPath (Join-Path $dir 'RESTORE.cmd') -Value $cmd -Encoding ASCII

    # Keep the 6 newest backups made by the launcher.
    Get-ChildItem -LiteralPath $backupsDir -Directory -Filter 'before-*' |
        Sort-Object CreationTime -Descending | Select-Object -Skip 6 |
        ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force -ErrorAction SilentlyContinue }

    Log-Msg "Backup saved: backups\$(Split-Path -Leaf $dir)  ($($files.Count) files)"
    $dir
}

function Restore-LastBackup {
    if (Get-Process -Name 'larp' -ErrorAction SilentlyContinue) {
        throw 'Close GTA VI (larp.exe) first before rolling back.'
    }
    $latest = $null
    if (Test-Path -LiteralPath $backupsDir) {
        $latest = Get-ChildItem -LiteralPath $backupsDir -Directory -Filter 'before-*' |
            Where-Object { $_.Name -notlike 'before-rollback-*' -and (Test-Path -LiteralPath (Join-Path $_.FullName 'files.txt')) } |
            Sort-Object CreationTime -Descending | Select-Object -First 1
    }
    if (-not $latest) {
        Log-Msg 'No update backup found yet (one is made before every update).'
        return
    }
    $info = Read-SimpleIni (Join-Path $latest.FullName 'backup.ini')
    $ans = [System.Windows.Forms.MessageBox]::Show(
        "Restore the co-op files saved before '$($info['reason'])' on $($info['created'])?`r`n(Version then: $($info['edition']))`r`n`r`nYour current files are backed up first. Saves are not touched.",
        'Roll Back',
        [System.Windows.Forms.MessageBoxButtons]::YesNo)
    if ($ans -ne [System.Windows.Forms.DialogResult]::Yes) { return }

    $null = New-InstallBackup 'rollback'
    $files = Get-Content -LiteralPath (Join-Path $latest.FullName 'files.txt')
    foreach ($rel in $files) {
        if (-not $rel) { continue }
        $dst = Join-Path $Root $rel
        New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
        Copy-Item -LiteralPath (Join-Path $latest.FullName $rel) -Destination $dst -Force
    }
    $savedExe = Join-Path $latest.FullName 'launcher.exe'
    if ($info['launcher_exe'] -and (Test-Path -LiteralPath $savedExe)) {
        Copy-Item -LiteralPath $savedExe -Destination $info['launcher_exe'] -Force
    }
    $script:updCfg = Read-SimpleIni $updatesIni
    Log-Msg "Rolled back to the files from $($latest.Name)."
    [System.Windows.Forms.MessageBox]::Show('Roll back done. Close and reopen the launcher.', 'Roll Back') | Out-Null
}

# --- Updates from the project's GitHub releases ---
$script:updTask = $null
$script:updClient = $null
$script:updBusy = $false
$script:updManual = $false
$script:updRelease = $null

function ConvertTo-ReleaseVersion([string]$Tag) {
    if ($Tag -match '(\d+)\.(\d+)(?:\.(\d+))?(?:\.(\d+))?') {
        $parts = @($Matches[1], $Matches[2], $(if ($Matches[3]) { $Matches[3] } else { '0' }), $(if ($Matches[4]) { $Matches[4] } else { '0' }))
        return [version]($parts -join '.')
    }
    $null
}

function Set-UpdateLabel([string]$Text, $Color) {
    $lblUpd.Text = $Text
    $lblUpd.ForeColor = $Color
}

function Start-UpdateCheck([switch]$Manual) {
    if ($script:updBusy) { return }
    $script:updManual = [bool]$Manual
    Set-UpdateLabel "Installed: $(Get-InstalledEdition)  |  Checking GitHub..." $colMuted
    $btnUpdCheck.Enabled = $false
    if ($updateApi -notmatch '^https?://') {
        # Local JSON file (testing).
        try { Complete-UpdateCheck (Get-Content -LiteralPath $updateApi -Raw) }
        catch { Fail-UpdateCheck $_.Exception.Message }
        return
    }
    try {
        Add-Type -AssemblyName System.Net.Http
        $client = New-Object System.Net.Http.HttpClient
        $client.Timeout = [TimeSpan]::FromSeconds(15)
        $client.DefaultRequestHeaders.UserAgent.ParseAdd('larp-coop-launcher/4')
        $client.DefaultRequestHeaders.Accept.ParseAdd('application/vnd.github+json')
        $script:updClient = $client
        $script:updTask = $client.GetStringAsync($updateApi)
        $script:updBusy = $true
    } catch {
        Fail-UpdateCheck $_.Exception.Message
    }
}

# Called from the 1 s timer so the window never freezes while GitHub answers.
function Poll-UpdateCheck {
    if (-not $script:updBusy -or -not $script:updTask -or -not $script:updTask.IsCompleted) { return }
    $t = $script:updTask
    $script:updTask = $null
    $script:updBusy = $false
    try {
        if ($t.IsFaulted) {
            $e = $t.Exception.InnerException
            while ($e.InnerException) { $e = $e.InnerException }
            Fail-UpdateCheck $e.Message
        } elseif ($t.IsCanceled) {
            Fail-UpdateCheck 'GitHub did not answer in time'
        } else {
            Complete-UpdateCheck $t.Result
        }
    } catch {
        Fail-UpdateCheck $_.Exception.Message
    } finally {
        if ($script:updClient) { $script:updClient.Dispose(); $script:updClient = $null }
    }
}

function Fail-UpdateCheck([string]$Why) {
    $btnUpdCheck.Enabled = $true
    Set-UpdateLabel "Installed: $(Get-InstalledEdition)  |  Update check failed" $colRed
    if ($script:updManual) { Log-Msg "Update check failed: $Why" }
}

function Complete-UpdateCheck([string]$Json) {
    $btnUpdCheck.Enabled = $true
    $rel = $Json | ConvertFrom-Json
    $tag = [string]$rel.tag_name
    if (-not $tag) { throw 'GitHub answer had no release tag.' }
    $assets = @($rel.assets | ForEach-Object {
        [pscustomobject]@{ Name = [string]$_.name; Size = [long]$_.size; Url = [string]$_.browser_download_url }
    })
    $published = try { ([datetime]$rel.published_at).ToString('yyyy-MM-dd') } catch { '' }
    $script:updRelease = [pscustomobject]@{
        Tag       = $tag
        Version   = ConvertTo-ReleaseVersion $tag
        Page      = $(if ($rel.html_url) { [string]$rel.html_url } else { "https://github.com/$UPDATE_REPO/releases" })
        Published = $published
        Notes     = [string]$rel.body
        Pack      = $assets | Where-Object { $_.Name -eq 'larp-coop-mod-pack.zip' } | Select-Object -First 1
        Exe       = $assets | Where-Object { $_.Name -eq 'GTA6-Coop-Launcher.exe' } | Select-Object -First 1
    }
    Set-UpdateKeys @{ last_check = (Get-Date -Format s); latest_seen = $tag }

    $r = $script:updRelease
    $installedTag = Get-InstalledEdition
    $installedVer = ConvertTo-ReleaseVersion $installedTag
    $newer = $r.Version -and $installedVer -and ($r.Version -gt $installedVer)
    $skipped = ((Get-Val $script:updCfg 'skip_tag' '') -eq $tag)

    if (-not $newer) {
        Set-UpdateLabel "Installed: $installedTag  |  Up to date (latest $tag)" ([System.Drawing.Color]::FromArgb(88, 236, 152))
        $btnUpdInstall.Enabled = $false
        $btnUpdSkip.Enabled = $false
        if ($script:updManual) { Log-Msg "No update: the newest release is $tag (you have $installedTag)." }
        return
    }
    if (-not $r.Pack) {
        Set-UpdateLabel "Release $tag has no mod pack  |  see Release Page" $colAmber
        $btnUpdInstall.Enabled = $false
        Log-Msg "Release $tag is out, but it has no larp-coop-mod-pack.zip to install automatically."
        return
    }
    if ($skipped -and -not $script:updManual) {
        Set-UpdateLabel "Installed: $installedTag  |  $tag skipped" $colMuted
        $btnUpdInstall.Enabled = $true
        return
    }
    Set-UpdateLabel "UPDATE AVAILABLE: $tag ($published)  |  Installed: $installedTag" $colAmber
    $btnUpdInstall.Enabled = $true
    $btnUpdSkip.Enabled = $true
    Log-Msg "Update available: $tag ($published). Click 'Install Update' (a backup is made first)."
    if ($r.Notes) {
        $first = ($r.Notes -split "`r?`n" | Where-Object { $_.Trim() } | Select-Object -First 3) -join ' / '
        if ($first.Length -gt 200) { $first = $first.Substring(0, 200) + '...' }
        Log-Msg "  Notes: $first"
    }
    if ($chkUpdAutoInstall.Checked -and -not $skipped) {
        if (Get-Process -Name 'larp' -ErrorAction SilentlyContinue) {
            Log-Msg '  Auto-install waits until GTA VI is closed.'
        } else {
            try { Install-ReleaseUpdate -Auto } catch { Log-Msg "Auto-install failed: $($_.Exception.Message)" }
        }
    }
}

function Get-ReleaseAsset($Asset, [string]$OutFile) {
    if ($Asset.Url -notmatch '^https?://') {
        Copy-Item -LiteralPath $Asset.Url -Destination $OutFile -Force   # local file (testing)
    } else {
        Invoke-WebRequest -Uri $Asset.Url -OutFile $OutFile -UseBasicParsing -Headers @{ 'User-Agent' = 'larp-coop-launcher/4' }
    }
    $len = (Get-Item -LiteralPath $OutFile).Length
    if ($Asset.Size -gt 0 -and $len -ne $Asset.Size) {
        throw "$($Asset.Name) download is incomplete ($len of $($Asset.Size) bytes)."
    }
    $len
}

function Test-FileMagic([string]$Path, [byte[]]$Magic) {
    $fs = [System.IO.File]::OpenRead($Path)
    try {
        $buf = New-Object byte[] $Magic.Length
        $n = $fs.Read($buf, 0, $Magic.Length)
        if ($n -ne $Magic.Length) { return $false }
        for ($i = 0; $i -lt $Magic.Length; $i++) { if ($buf[$i] -ne $Magic[$i]) { return $false } }
        $true
    } finally { $fs.Dispose() }
}

function Install-ReleaseUpdate([switch]$Auto) {
    $r = $script:updRelease
    if (-not $r -or -not $r.Pack) { Log-Msg 'Nothing to install - click Check Now first.'; return }
    if (Get-Process -Name 'larp' -ErrorAction SilentlyContinue) {
        throw 'Close GTA VI (larp.exe) first before updating.'
    }
    if (-not $Auto) {
        $dl = "larp-coop-mod-pack.zip ($([Math]::Round($r.Pack.Size / 1KB)) KB)"
        if ($r.Exe) { $dl += ", GTA6-Coop-Launcher.exe ($([Math]::Round($r.Exe.Size / 1KB)) KB)" }
        $ans = [System.Windows.Forms.MessageBox]::Show(
            "Install $($r.Tag) from GitHub ($UPDATE_REPO)?`r`n`r`nDownloads: $dl`r`n`r`nThis replaces the co-op mod and the launcher. Your saves, name and settings are kept. Both players should be on the same version.`r`n`r`nA backup is made first. 'Roll Back Last Update' (or RESTORE.cmd in the backups folder) brings this version back.",
            "Install $($r.Tag)",
            [System.Windows.Forms.MessageBoxButtons]::YesNo,
            [System.Windows.Forms.MessageBoxIcon]::Question)
        if ($ans -ne [System.Windows.Forms.DialogResult]::Yes) { return }
    }

    Save-AllSettings
    $backupDir = New-InstallBackup "update-$($r.Tag)"
    $changed = $false
    $tmp = Join-Path $env:TEMP ('larp-upd-' + [guid]::NewGuid().ToString('n'))
    $zipFile = Join-Path $tmp 'larp-coop-mod-pack.zip'
    $extDir = Join-Path $tmp 'extract'
    New-Item -ItemType Directory -Force $tmp, $extDir | Out-Null
    try {
        # Download and check everything first, so a bad download never leaves a half-installed mod.
        Log-Msg "Downloading $($r.Tag) mod pack..."
        $len = Get-ReleaseAsset $r.Pack $zipFile
        if (-not (Test-FileMagic $zipFile ([byte[]](0x50, 0x4B)))) { throw 'The mod pack is not a ZIP file.' }
        Log-Msg "  Downloaded $([Math]::Round($len / 1KB, 1)) KB."
        Expand-Archive -LiteralPath $zipFile -DestinationPath $extDir -Force
        if (-not (Get-ChildItem -LiteralPath $extDir -Recurse -Filter 'coop_mod.dll' | Select-Object -First 1)) {
            throw 'The mod pack has no coop_mod.dll - nothing was changed.'
        }
        $exeTmp = $null
        if ($r.Exe) {
            $exeTmp = Join-Path $tmp 'GTA6-Coop-Launcher.exe'
            Log-Msg 'Downloading the new launcher exe...'
            $null = Get-ReleaseAsset $r.Exe $exeTmp
            if (-not (Test-FileMagic $exeTmp ([byte[]](0x4D, 0x5A)))) { throw 'The launcher download is not a Windows program - nothing was changed.' }
        }

        Log-Msg 'Installing...'
        $changed = $true
        $null = Install-ModPackFiles $extDir
        if ($exeTmp) {
            $exeDst = if ($launcherExe) { $launcherExe } else { Join-Path $Root 'GTA6-Coop-Launcher.exe' }
            Copy-Item -LiteralPath $exeTmp -Destination $exeDst -Force
            Log-Msg "  Installed $(Split-Path -Leaf $exeDst)"
        }
        Set-UpdateKeys @{ installed = $r.Tag; skip_tag = '' }
        Set-UpdateLabel "Installed: $($r.Tag)  |  Updated - reopen the launcher" ([System.Drawing.Color]::FromArgb(88, 236, 152))
        $btnUpdInstall.Enabled = $false
        $btnUpdSkip.Enabled = $false
        Log-Msg "SUCCESS: updated to $($r.Tag). Close and reopen the launcher."
        [System.Windows.Forms.MessageBox]::Show("Updated to $($r.Tag).`r`nClose and reopen the launcher to use it.", 'Update installed') | Out-Null
    } catch {
        if (-not $changed) {
            # Nothing was replaced, so this backup would only confuse Roll Back.
            Remove-Item -LiteralPath $backupDir -Recurse -Force -ErrorAction SilentlyContinue
        }
        throw
    } finally {
        Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    }
    Refresh-Status
}

# --- Launch (normal or Safe Start) ---
function Start-Game([switch]$Safe) {
    Save-AllSettings
    if ($script:larpDl) {
        [System.Windows.Forms.MessageBox]::Show("larp $($script:larpDl.Rel.Tag) is still downloading ($(Get-LarpDownloadPercent)%).`r`nPress Play again when the launcher says it is installed.", 'larp update') | Out-Null
        return
    }
    $hasValidGame = $false
    if (Test-Path -LiteralPath $gameDirFile) {
        $gdCheck = (Get-Content -LiteralPath $gameDirFile -TotalCount 1).Trim()
        if ($gdCheck -and (Test-Path -LiteralPath (Join-Path $gdCheck 'game_scarlett_master.exe'))) { $hasValidGame = $true }
    }
    if (-not $hasValidGame) {
        if (-not (Find-ScarlettExeAuto)) {
            if (-not (Prompt-GameDir)) { return }
        }
    }
    if (-not (Test-Path -LiteralPath (Join-Path $binDir 'larp.exe'))) {
        Log-Msg 'bin\larp.exe missing — auto-downloading official larp release...'
        Install-LarpFromGitHub -ForceFull
        if (-not (Test-Path -LiteralPath (Join-Path $binDir 'larp.exe'))) { return }
    }

    $isSeriesS = ($cbConsole.SelectedIndex -eq 1)
    if ($rbSp.Checked) {
        $spScript = Join-Path $binDir 'launch.ps1'
        if ((Test-Path -LiteralPath $spScript) -and -not $Safe) {
            Log-Msg 'Launching SINGLEPLAYER (Main Save data\, co-op mod disabled)...'
            $argStr = "-NoProfile -ExecutionPolicy Bypass -File `"$spScript`"" + $(if ($isSeriesS) { ' -SeriesS' } else { '' })
            Start-Process powershell -ArgumentList $argStr -WorkingDirectory $Root -WindowStyle Minimized
        } else {
            Log-Msg $(if ($Safe) { 'SAFE START: Singleplayer (data\) with all mods switched off...' } else { 'Launching SINGLEPLAYER (Main Save data\)...' })
            $gd = (Get-Content -LiteralPath $gameDirFile -TotalCount 1).Trim()
            $title = Join-Path $gd 'game_scarlett_master.exe'
            $noMods = if ($Safe) { "`$env:LARP_NO_MODS='1'; " } else { '' }
            $cmd = "`$env:LARP_CACHE_DIR='$Root\cache'; `$env:LARP_DATA_DIR='$Root\data'; Remove-Item env:LARP_MOD_PROFILE -ErrorAction SilentlyContinue; $noMods`$env:LARP_FRAME_RATE='$($fpsMap[$cbFps.SelectedIndex])'; & '$binDir\larp.exe' run `"$title`" --execute $(if ($isSeriesS) { '--console series-s' } else { '' }) -- -skipToIIS"
            Start-Process powershell -ArgumentList "-NoProfile -ExecutionPolicy Bypass -Command `"$cmd`"" -WorkingDirectory $Root -WindowStyle Minimized
        }
        return
    }

    $coopDll = Join-Path $modsDir 'coop_mod.dll'
    $coopScript = Join-Path $binDir 'launch-coop.ps1'
    # Safe Start does not need the mod, so never download it for a safe launch.
    if (-not $Safe -and ((-not (Test-Path -LiteralPath $coopDll)) -or (-not (Test-Path -LiteralPath $coopScript)))) {
        $fid = Extract-DriveFileId $tbDrive.Text
        if ($fid) {
            Log-Msg 'Co-op Mod missing — auto-downloading from Google Drive before launch...'
            Install-ModFromDrive
        } else {
            throw 'Missing Co-op Mod and no Google Drive link is set in Section 4!'
        }
    }
    if (-not (Test-Path -LiteralPath $coopScript)) {
        throw 'Missing bin\launch-coop.ps1!'
    }
    $cleanName = Sanitize-PlayerName $tbName.Text $defaultUser
    if ($Safe) {
        Log-Msg "SAFE START: co-op profile (data-coop\) with the co-op mod switched OFF..."
    } else {
        Log-Msg "Launching ONLINE CO-OP as '$cleanName' (Isolated data-coop\ + Live Name HUD + F5 Menu)..."
    }
    $argStr = "-NoProfile -ExecutionPolicy Bypass -File `"$coopScript`" -Slot coop -PlayerName `"$cleanName`"" +
        $(if ($isSeriesS) { ' -SeriesS' } else { '' }) + $(if ($Safe) { ' -SafeMode' } else { '' })
    Start-Process powershell -ArgumentList $argStr -WorkingDirectory $Root -WindowStyle Minimized
}

# Tell the player about a crashed co-op session and point at Safe Start.
function Show-LastSessionHint {
    if (-not (Test-Path -LiteralPath $lastSessionIni)) { return }
    $ls = Read-SimpleIni $lastSessionIni
    if ($ls['exit_code'] -and $ls['exit_code'] -ne '0' -and $ls['safe_mode'] -ne 'on') {
        Log-Msg "[FAIL-SAFE] The last co-op session ended with error code $($ls['exit_code']) ($($ls['ended']))."
        Log-Msg '  If the co-op mod caused it, use SAFE START (mod off) to get into the game, then send logs\coop-mod.log.'
        $btnSafe.BackColor = [System.Drawing.Color]::FromArgb(150, 100, 20)
    }
}

# Writes one coop.ini key right away and pushes it to a running game.
function Set-CoopKeyLive([string]$Key, [string]$Value) {
    if ($script:suppressDbgEvents) { return }
    Write-KeyValuesPreserving $coopIni @{ $Key = $Value }
    if (Get-LiveModStatus) { [void](Send-ModCommand 'reload_config') }
}

function Install-ModFromDrive {
    Save-AllSettings
    $runningLarp = Get-Process -Name 'larp' -ErrorAction SilentlyContinue
    if ($runningLarp) {
        throw 'Close GTA VI (larp.exe) first before updating mods\coop_mod.dll!'
    }

    $fileId = Extract-DriveFileId $tbDrive.Text
    if (-not $fileId) {
        throw 'No valid Google Drive link or File ID set! Paste your shared Google Drive link in Section 4 first.'
    }

    Log-Msg "Downloading Co-op Mod Pack from Google Drive (ID=$fileId)..."
    $tmp = Join-Path $env:TEMP ('larp-gd-' + [guid]::NewGuid().ToString('n'))
    $zipFile = Join-Path $tmp 'larp-coop-mod-pack.zip'
    $extDir  = Join-Path $tmp 'extract'
    New-Item -ItemType Directory -Force $tmp, $extDir | Out-Null

    try {
        $byteLen = Download-DriveZip $fileId $zipFile
        Log-Msg "Downloaded $([Math]::Round($byteLen / 1KB, 1)) KB. Installing mod files (preserving your name & coop.ini)..."
        Expand-Archive -LiteralPath $zipFile -DestinationPath $extDir -Force

        $null = New-InstallBackup 'google-drive'
        $launcherUpdated = Install-ModPackFiles $extDir -ApplyHostSaveToCoop

        Log-Msg 'SUCCESS: Co-op Mod Pack updated from Google Drive!'
        if ($launcherUpdated) {
            Log-Msg '[NOTE] Launcher UI was updated too — reopen Play-GTA6.cmd anytime to use the latest UI.'
        }
    } finally {
        Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    }
    Refresh-Status
}

function Run-FixEverything([switch]$QuietNoPrompt) {
    Log-Msg '=== Running Auto-Setup & Fix Everything ==='
    Save-AllSettings

    # 1. Verify or Auto-Find game_scarlett_master.exe
    $gameOk = $false
    if (Test-Path -LiteralPath $gameDirFile) {
        $gd = (Get-Content -LiteralPath $gameDirFile -TotalCount 1).Trim()
        if ($gd -and (Test-Path -LiteralPath (Join-Path $gd 'game_scarlett_master.exe'))) {
            $gameOk = $true
            $lblScarlettBadge.Text = 'Scarlett EXE linked (ready for larp)'
            $lblScarlettBadge.ForeColor = $colCyan
            Log-Msg "[OK] Scarlett EXE folder: $gd"
        }
    }
    if (-not $gameOk) {
        $gameOk = Find-ScarlettExeAuto
    }
    if (-not $gameOk -and -not $QuietNoPrompt) {
        Log-Msg '[!] Scarlett EXE not auto-found — opening file picker...'
        if (-not (Prompt-GameDir)) { Log-Msg '[INFO] Pick game_scarlett_master.exe before clicking PLAY GAME.' }
    }

    # 2. Ensure larp.exe exists (auto-download official GitHub release for GPU)
    if (-not (Test-Path -LiteralPath (Join-Path $binDir 'larp.exe'))) {
        Log-Msg "[!] bin\larp.exe missing — downloading official GitHub release for $gpuVendor..."
        Install-LarpFromGitHub -ForceFull
    } else {
        Log-Msg '[OK] bin\larp.exe is installed.'
    }

    # 3. Ensure coop_mod.dll exists (auto-download from Google Drive if URL/ID set)
    if (-not (Test-Path -LiteralPath (Join-Path $modsDir 'coop_mod.dll'))) {
        $fid = Extract-DriveFileId $tbDrive.Text
        if ($fid) {
            Log-Msg '[!] mods\coop_mod.dll missing — downloading automatically from Google Drive...'
            Install-ModFromDrive
        } else {
            Log-Msg '[WARN] mods\coop_mod.dll missing and no Google Drive link set yet.'
        }
    } else {
        Log-Msg '[OK] mods\coop_mod.dll is installed.'
    }

    # 4. Ensure isolated co-op save exists
    $coopSaves = Join-Multi @($Root, 'data-coop', '7952987A', 'saves')
    $clonePs   = Join-Path $binDir 'clone-save.ps1'
    if (-not (Test-Path -LiteralPath $coopSaves)) {
        if (Test-Path -LiteralPath $clonePs) {
            try {
                Log-Msg '[!] Cloning main save to isolated data-coop\ profile...'
                & $clonePs -Slot coop | ForEach-Object { Log-Msg "  $_" }
            } catch {
                Log-Msg "[INFO] No existing main save to clone yet ($($_.Exception.Message)) — game will start fresh in data-coop\."
            }
        }
    } else {
        Log-Msg '[OK] Isolated data-coop\ save profile is ready.'
    }

    # 5. Check firewall rule if hosting
    if ($cbRole.SelectedIndex -eq 0) {
        $fw = Get-NetFirewallRule -DisplayName 'larp Co-op UDP 27960' -ErrorAction SilentlyContinue
        if ($fw) {
            Log-Msg '[OK] Windows Firewall rule for Host UDP 27960 is active.'
        } else {
            Log-Msg '[TIP] Hosting mode: click "Allow Host Firewall (UDP 27960)" once so your friend can reach you.'
        }
    }

    Refresh-Status
    Log-Msg '=== Fix Everything complete! Ready to Play! ==='
}

# --- Wire Interactive Events ---
$tbName.Add_TextChanged({
    $lblHeaderPlayer.Text = "Player: $(Sanitize-PlayerName $tbName.Text $defaultUser)"
})

$cbRole.Add_SelectedIndexChanged({
    $isJoin = ($cbRole.SelectedIndex -eq 1)
    $btnClone.Text = if ($isJoin) { 'Use Host Save' } else { 'Reset Co-op Save' }
    if ($isJoin -and ($tbName.Text.Trim() -ieq 'Host' -or -not $tbName.Text.Trim())) {
        $tbName.Text = $defaultUser
        Log-Msg "Switched to Join mode — set Player Name to '$defaultUser' (edit anytime)."
    } elseif (-not $isJoin -and ($tbName.Text.Trim() -ieq 'Player2')) {
        $tbName.Text = $defaultUser
    }
    Refresh-LivePanel
})

$btnPlay.Add_Click({
    try { Start-Game }
    catch {
        Log-Msg "ERROR: $($_.Exception.Message)"
        [System.Windows.Forms.MessageBox]::Show($_.Exception.Message, 'Launch Error') | Out-Null
    }
})

$btnSafe.Add_Click({
    try { Start-Game -Safe }
    catch {
        Log-Msg "ERROR: $($_.Exception.Message)"
        [System.Windows.Forms.MessageBox]::Show($_.Exception.Message, 'Safe Start Error') | Out-Null
    }
})

# --- Card 5: updates, debug & fail-safe ---
$btnUpdCheck.Add_Click({ Start-UpdateCheck -Manual })

$btnUpdNotes.Add_Click({
    $url = if ($script:updRelease) { $script:updRelease.Page } else { "https://github.com/$UPDATE_REPO/releases" }
    Start-Process $url
})

$btnUpdInstall.Add_Click({
    try { Install-ReleaseUpdate }
    catch {
        Log-Msg "UPDATE FAILED: $($_.Exception.Message)"
        Log-Msg '  Nothing is lost: use Roll Back Last Update if the mod no longer starts.'
        [System.Windows.Forms.MessageBox]::Show($_.Exception.Message, 'Update failed') | Out-Null
    }
})

$btnUpdSkip.Add_Click({
    if (-not $script:updRelease) { return }
    Set-UpdateKeys @{ skip_tag = $script:updRelease.Tag }
    $btnUpdSkip.Enabled = $false
    Set-UpdateLabel "Installed: $(Get-InstalledEdition)  |  $($script:updRelease.Tag) skipped" $colMuted
    Log-Msg "Skipping $($script:updRelease.Tag). 'Check Now' still shows it."
})

$btnRollback.Add_Click({
    try { Restore-LastBackup }
    catch { Log-Msg "ROLL BACK FAILED: $($_.Exception.Message)" }
})

$chkUpdAuto.Add_CheckedChanged({ Save-UpdatePrefs })
$chkUpdAutoInstall.Add_CheckedChanged({ Save-UpdatePrefs })
$chkLarpAuto.Add_CheckedChanged({ Save-UpdatePrefs })

$chkDbgPanel.Add_CheckedChanged({
    Set-CoopKeyLive 'debug_overlay' $(if ($chkDbgPanel.Checked) { 'on' } else { 'off' })
})
$chkDbgLog.Add_CheckedChanged({
    Set-CoopKeyLive 'log_level' $(if ($chkDbgLog.Checked) { 'debug' } else { 'info' })
})
$chkHostSync.Add_CheckedChanged({
    Set-CoopKeyLive 'sync_host_save' $(if ($chkHostSync.Checked) { 'on' } else { 'off' })
})

$btnResync.Add_Click({
    if (Send-ModCommand 'resync_peer') { Log-Msg '[LIVE] Asked the game to resync Player 2.' }
})

$btnModLog.Add_Click({
    $modLog = Join-Path $logsDir 'coop-mod.log'
    if (Test-Path -LiteralPath $modLog) { Start-Process notepad.exe -ArgumentList "`"$modLog`"" }
    else { Log-Msg 'logs\coop-mod.log does not exist yet (it appears after the first co-op launch).' }
})

$btnSaveCoop.Add_Click({
    Save-AllSettings -SyncLive
    Log-Msg "Saved settings (Player Name='$($tbName.Text)', Role=$(if ($cbRole.SelectedIndex -eq 1) { 'Join' } else { 'Host' }))."
    Refresh-LivePanel
})

$btnCopyInv.Add_Click({
    Save-AllSettings
    $st = Get-LiveModStatus
    $invite = if ($st -and $st.invite_string) {
        $st.invite_string
    } else {
        $ip = Get-LocalLanIp
        "${ip}:27960 | $($tbToken.Text.Trim())"
    }
    [System.Windows.Forms.Clipboard]::SetText($invite)
    Log-Msg "Copied Invite to clipboard: $invite"
    if (-not ($st -and $st.upnp_external)) {
        Log-Msg '[TIP] Once GTA VI is running in Host mode with UPnP, Copy Invite automatically uses your public WAN IP!'
    }
})

$btnPasteInv.Add_Click({
    try {
        $raw = [System.Windows.Forms.Clipboard]::GetText()
        if (-not $raw -or -not $raw.Trim()) {
            Log-Msg 'Clipboard is empty! Copy your friend''s "IP:PORT | TOKEN" invite first.'
            return
        }
        $trimmed = $raw.Trim()
        $parts = $trimmed -split '\|', 2
        $hostPart = $parts[0].Trim()
        $tokPart  = if ($parts.Count -ge 2) { $parts[1].Trim() } else { '' }
        if ($hostPart -notmatch '^[^:\s]+:\d{1,5}$') {
            Log-Msg "Clipboard text '$trimmed' is not a valid IP:PORT (or IP:PORT | TOKEN)."
            return
        }
        $tbHost.Text = $hostPart
        if ($tokPart) { $tbToken.Text = $tokPart }
        $cbRole.SelectedIndex = 1
        $chkAutoConn.Checked = $true
        Save-AllSettings -SyncLive
        Log-Msg "Applied Host Invite ($hostPart) and switched to Join mode!"
        if (Get-LiveModStatus) {
            [void](Send-ModCommand 'connect')
        }
    } catch {
        Log-Msg "Paste Invite failed: $($_.Exception.Message)"
    }
})

# Live Companion Controls
$btnLiveNet.Add_Click({
    $st = Get-LiveModStatus
    if (-not $st) { return }
    if ($st.net_active) {
        if (Send-ModCommand 'disconnect') { Log-Msg '[LIVE] Sent Disconnect to GTA VI.' }
    } else {
        Save-AllSettings -SyncLive
        if (Send-ModCommand 'connect') { Log-Msg '[LIVE] Sent Connect/Host to GTA VI.' }
    }
})

$btnLiveTp.Add_Click({
    if (Send-ModCommand 'teleport_peer') { Log-Msg '[LIVE] Sent Teleport to Peer.' }
})

$btnLiveCash.Add_Click({
    if (Send-ModCommand 'send_cash 1000') { Log-Msg '[LIVE] Sent $1,000 cash transfer to Peer.' }
})

$btnLiveMenu.Add_Click({
    if (Send-ModCommand 'toggle_menu') { Log-Msg '[LIVE] Toggled in-game F5 Co-op Menu.' }
})

$btnLiveSave.Add_Click({
    if (Send-ModCommand 'save_peer') { Log-Msg '[LIVE] Requested immediate Host P2 save flush.' }
})

$btnFindGame.Add_Click({ [void](Find-ScarlettExeAuto) })
$btnGameDir.Add_Click({ [void](Prompt-GameDir) })

$form.Add_DragEnter({
    param($s, $e)
    if ($e.Data.GetDataPresent([System.Windows.Forms.DataFormats]::FileDrop)) {
        $e.Effect = [System.Windows.Forms.DragDropEffects]::Copy
    }
})

$form.Add_DragDrop({
    param($s, $e)
    $dropped = $e.Data.GetData([System.Windows.Forms.DataFormats]::FileDrop)
    if ($dropped -and $dropped.Count -gt 0) {
        if (-not (Set-ScarlettExePath $dropped[0] -VerifyHash)) {
            Log-Msg "Dropped item did not contain game_scarlett_master.exe: $($dropped[0])"
        }
    }
})

$btnFixAll.Add_Click({
    try { Run-FixEverything }
    catch { Log-Msg "ERROR: $($_.Exception.Message)" }
})

$btnUpdLarp.Add_Click({
    try { Install-LarpFromGitHub }
    catch { Log-Msg "ERROR: $($_.Exception.Message)" }
})

$btnUpdMod.Add_Click({
    try { Install-ModFromDrive }
    catch { Log-Msg "ERROR: $($_.Exception.Message)" }
})

$btnClone.Add_Click({
    $toolsHostSave = Join-Multi @($toolsDir, 'host-save', '7952987A', 'saves')
    $isJoin = ($cbRole.SelectedIndex -eq 1)
    if ($isJoin -and (Test-Path -LiteralPath $toolsHostSave)) {
        $ans = [System.Windows.Forms.MessageBox]::Show(
            "Load the Host's default Story Save into data-coop\?`r`n(Gives you the Host's story state, Lucia at the house, & matching clothes. Your Singleplayer data\ save is never touched.)",
            'Use Host Story Save',
            [System.Windows.Forms.MessageBoxButtons]::YesNo
        )
        if ($ans -eq [System.Windows.Forms.DialogResult]::Yes) {
            try {
                if (Get-Process -Name 'larp' -ErrorAction SilentlyContinue) {
                    throw 'Close GTA VI (larp.exe) first before replacing saves.'
                }
                $coopSavesDst = Join-Multi @($Root, 'data-coop', '7952987A', 'saves')
                if (Test-Path -LiteralPath $coopSavesDst) { Remove-Item -LiteralPath $coopSavesDst -Recurse -Force }
                New-Item -ItemType Directory -Force $coopSavesDst | Out-Null
                Copy-Item -Path (Join-Path $toolsHostSave '*') -Destination $coopSavesDst -Recurse -Force
                Log-Msg 'Applied Host Story Save to data-coop\ (Lucia & Host unlocks ready!)'
                Refresh-Status
            } catch { Log-Msg "ERROR: $($_.Exception.Message)" }
        }
    } else {
        $ans = [System.Windows.Forms.MessageBox]::Show(
            "Overwrite data-coop\ with a fresh copy of your Singleplayer save (data\)?`r`nYour Singleplayer save is never modified.",
            'Reset Co-op Save',
            [System.Windows.Forms.MessageBoxButtons]::YesNo
        )
        if ($ans -eq [System.Windows.Forms.DialogResult]::Yes) {
            try {
                $clonePs = Join-Path $binDir 'clone-save.ps1'
                & $clonePs -Slot coop -Force | ForEach-Object { Log-Msg $_ }
                Refresh-Status
            } catch { Log-Msg "ERROR: $($_.Exception.Message)" }
        }
    }
})

$btnFirewall.Add_Click({
    try {
        Log-Msg 'Requesting Administrator permission to allow inbound UDP 27960...'
        $cmd = "netsh advfirewall firewall delete rule name=`"larp Co-op UDP 27960`" >nul 2>&1 & netsh advfirewall firewall add rule name=`"larp Co-op UDP 27960`" dir=in action=allow protocol=UDP localport=27960"
        Start-Process cmd.exe -ArgumentList "/c $cmd" -Verb RunAs -Wait
        Log-Msg 'Windows Firewall rule added for UDP 27960!'
    } catch { Log-Msg "Firewall setup cancelled or failed: $($_.Exception.Message)" }
})

$btnUpnpTest.Add_Click({
    $bot = Find-BotExe
    if (-not $bot) { Log-Msg 'coop-bot.exe not found yet — click "Update Mod (Google Drive)" first.'; return }
    Start-Process cmd.exe -ArgumentList "/k `"$bot`" --test-upnp --port 27960" -WorkingDirectory $Root
})

$btnBot.Add_Click({
    Save-AllSettings
    $bot = Find-BotExe
    if (-not $bot) { Log-Msg 'coop-bot.exe not found yet — click "Update Mod (Google Drive)" first.'; return }
    $tok = $tbToken.Text.Trim()
    Start-Process cmd.exe -ArgumentList "/k `"$bot`" --bot --target 127.0.0.1:27960 --token `"$tok`" --mode follow --name BotP2" -WorkingDirectory $Root
    Log-Msg 'Launched Solo Bot (BotP2) in follow mode.'
})

$btnLogs.Add_Click({
    Start-Process explorer.exe $logsDir
})

$btnClean.Add_Click({
    $ps = Join-Path $binDir 'cleanup-larp-folder.ps1'
    if (Test-Path -LiteralPath $ps) {
        try {
            & $ps -Root $Root | ForEach-Object { Log-Msg $_ }
        } catch { Log-Msg "Cleanup error: $($_.Exception.Message)" }
    } else {
        Log-Msg 'cleanup-larp-folder.ps1 not found.'
    }
})

$btnPack.Add_Click({
    Save-AllSettings
    $ps = Join-Path $binDir 'build-release-packs.ps1'
    if (Test-Path -LiteralPath $ps) {
        try {
            & $ps -Root $Root | ForEach-Object { Log-Msg $_ }
        } catch { Log-Msg "Packager error: $($_.Exception.Message)" }
    } else {
        Log-Msg 'build-release-packs.ps1 not found.'
    }
})

# --- Real-Time Companion Polling Timer (1 Hz) ---
$liveTimer = New-Object System.Windows.Forms.Timer
$liveTimer.Interval = 1000
$liveTimer.Add_Tick({
    Refresh-LivePanel
    Poll-UpdateCheck
    Poll-LarpUpdate
})
$liveTimer.Start()

$form.Add_FormClosed({
    $liveTimer.Stop()
    $liveTimer.Dispose()
    if ($script:updClient) { $script:updClient.Dispose() }
    if ($script:larpClient) { $script:larpClient.Dispose() }
    if ($script:larpDl) { $script:larpDl.Client.CancelAsync() }
})

$form.Add_Shown({
    $needsLarp = -not (Test-Path -LiteralPath (Join-Path $binDir 'larp.exe'))
    $needsMod  = (-not (Test-Path -LiteralPath (Join-Path $modsDir 'coop_mod.dll'))) -and ($null -ne (Extract-DriveFileId $tbDrive.Text))
    $needsGame = $true
    if (Test-Path -LiteralPath $gameDirFile) {
        $gd = (Get-Content -LiteralPath $gameDirFile -TotalCount 1).Trim()
        if ($gd -and (Test-Path -LiteralPath (Join-Path $gd 'game_scarlett_master.exe'))) { $needsGame = $false }
    }
    if ($needsLarp -or $needsMod -or $needsGame) {
        Log-Msg 'First-run auto-setup detected — automatically pulling missing components...'
        try { Run-FixEverything -QuietNoPrompt }
        catch { Log-Msg "Auto-setup note: $($_.Exception.Message)" }
    }
    Show-LastSessionHint
    if ($chkUpdAuto.Checked) { Start-UpdateCheck }
    if ($chkLarpAuto.Checked -and -not $needsLarp) { Start-LarpCheck }
})

$script:suppressDbgEvents = $false
Refresh-Status
Refresh-LivePanel
Log-Msg "Launcher ready. Detected $gpuVendor ($gpuName) | Player: $initName."
Log-Msg 'Set your name on the Co-op page ("Save & apply live" works while playing), then hit PLAY.'
[void]$form.ShowDialog()
