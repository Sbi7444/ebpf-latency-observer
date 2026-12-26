# Windows companion for the loopback eBPF Latency Observer server.
param(
    [ValidateRange(1,65535)][int]$Port = 8767,
    [ValidateRange(0,9999)][int]$Source = 0,
    [switch]$Check,
    [switch]$OpenDashboard,
    [switch]$CloseWithServer,
    [switch]$ParentPipe,
    [string]$Preview,
    # Build the window and start polling, then return without showing it. Used by tests.
    [switch]$NoShow
)
$ErrorActionPreference = 'Stop'
if ($ParentPipe) {
    # EOF means our owning Python session ended, even if its port was reused.
    $parentInput = [Console]::OpenStandardInput()
    $parentDone = $parentInput.ReadAsync([byte[]]::new(1), 0, 1)
}
Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase, System.Net.Http, System.Windows.Forms
$baseUrl = "http://127.0.0.1:$Port"
[xml]$layout = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'overlay.xaml')
$window = [Windows.Markup.XamlReader]::Load([System.Xml.XmlNodeReader]::new($layout))
$ui = @{}
foreach ($item in $layout.SelectNodes('//*[@Name]')) {
    $ui[$item.Name] = $window.FindName($item.Name)
}
$gray = '#8D8D99'
$panelWidth = 278.0
$slide = $ui.Panel.RenderTransform
$hwnd = [Windows.Interop.WindowInteropHelper]::new($window).EnsureHandle()
$dock = @{ Expanded = $false; Pinned = $false; Screen = $null; Bounds = $null; Offset = 48.0; Checked = [DateTime]::MinValue }

function Get-ObserverArea($screen) {
    # Monitor work areas arrive in device pixels. WPF positions use DIPs.
    $fromDevice = [Windows.Interop.HwndSource]::FromHwnd($hwnd).CompositionTarget.TransformFromDevice
    $r = $screen.WorkingArea
    [Windows.Rect]::new($fromDevice.Transform([Windows.Point]::new($r.Left, $r.Top)),
                        $fromDevice.Transform([Windows.Point]::new($r.Right, $r.Bottom)))
}
function Set-ObserverDock($screen, [double]$offset) {
    # The tab touches the right edge of this monitor's work area and stays fully on screen.
    $area = Get-ObserverArea $screen
    $height = [Math]::Max($window.ActualHeight, $ui.Tab.Height)
    $offset = [Math]::Max(0.0, [Math]::Min($offset, $area.Height - $height))
    $window.Left = $area.Right - $window.Width
    $window.Top = $area.Top + $offset
    $dock.Screen = $screen
    $dock.Bounds = $screen.WorkingArea
    $dock.Offset = $offset
}
function Set-ObserverDockHere {
    $screen = [Windows.Forms.Screen]::FromHandle($hwnd)
    Set-ObserverDock $screen ($window.Top - (Get-ObserverArea $screen).Top)
}
Set-ObserverDock ([Windows.Forms.Screen]::PrimaryScreen) 48
$window.Add_SizeChanged({ Set-ObserverDock $dock.Screen $dock.Offset })

$collapse = [Windows.Threading.DispatcherTimer]::new()
$collapse.Interval = [TimeSpan]::FromSeconds(1)
$collapse.Add_Tick({
    $collapse.Stop()
    if ($dock.Expanded -and !$dock.Pinned -and !$window.IsMouseOver) { Move-ObserverPanel $false }
})
function Request-ObserverCollapse {
    # Restart, so the panel always stays one full second after the cursor leaves.
    $collapse.Stop()
    if ($dock.Expanded -and !$dock.Pinned) { $collapse.Start() }
}
function Move-ObserverPanel([bool]$open) {
    $collapse.Stop()
    $dock.Expanded = $open
    if ($open) {
        $ui.Panel.Visibility = 'Visible'
        Show-ObserverSample
    }
    $motion = [Windows.Media.Animation.DoubleAnimation]::new($(if ($open) { 0.0 } else { $panelWidth }),
        [Windows.Duration]::new([TimeSpan]::FromMilliseconds(180)))
    $motion.EasingFunction = [Windows.Media.Animation.QuadraticEase]::new()
    # A hidden panel is neither rendered nor updated. Polling continues for the tab.
    $motion.Add_Completed({ if (!$dock.Expanded) { $ui.Panel.Visibility = 'Hidden' } })
    $slide.BeginAnimation([Windows.Media.TranslateTransform]::XProperty, $motion)
    $ui.Arrow.RenderTransform.Angle = if ($open) { 180 } else { 0 }
    $ui.Tab.ToolTip = if ($open) { 'Hide Observer' } else { 'Show Observer' }
    if ($open -and !$window.IsMouseOver) { Request-ObserverCollapse }
}
function Set-ObserverPin([bool]$pinned) {
    $dock.Pinned = $pinned
    $ui.Pin.Background = if ($pinned) { '#34BD1B36' } else { '#08BD1B36' }
    $ui.Pin.Content.RenderTransform = [Windows.Media.RotateTransform]::new($(if ($pinned) { 0 } else { 45 }), 8, 8)
    $ui.Pin.ToolTip = if ($pinned) { 'Unpin. Collapse after the cursor leaves.' } else { 'Pin open' }
    if ($pinned) { $collapse.Stop() } elseif (!$window.IsMouseOver) { Request-ObserverCollapse }
}
Set-ObserverPin $false
$ui.Tab.Add_Click({ Move-ObserverPanel (!$dock.Expanded) })
$ui.Pin.Add_Click({ Set-ObserverPin (!$dock.Pinned) })

$window.Opacity = $ui.OpacityControl.Value
$window.Add_MouseEnter({ $collapse.Stop(); $window.Opacity = 1 })
$window.Add_MouseLeave({ $window.Opacity = $ui.OpacityControl.Value; Request-ObserverCollapse })
$ui.OpacityControl.Add_ValueChanged({ if (!$window.IsMouseOver) { $window.Opacity = $ui.OpacityControl.Value } })
$ui.Grip.Add_MouseLeftButtonDown({
    if ($_.ClickCount -eq 2) {
        Set-ObserverDock ([Windows.Forms.Screen]::PrimaryScreen) 48
    } else {
        # Any monitor works. The panel snaps back to that monitor's right edge.
        $window.DragMove()
        Set-ObserverDockHere
        if (!$window.IsMouseOver) { Request-ObserverCollapse }
    }
})
$ui.ExitButton.Add_Click({ $window.Close() })
$ui.Open.Add_Click({ Start-Process "$baseUrl/?source=$Source" })
$ui.Fold.Add_Click({
    if ($ui.Body.Visibility -eq 'Visible') {
        $ui.Body.Visibility = 'Collapsed'
        $ui.Fold.Content = '+'
    } else {
        $ui.Body.Visibility = 'Visible'
        $ui.Fold.Content = [char]0x2212
    }
})
$client = [Net.Http.HttpClient]::new()
$client.Timeout = [TimeSpan]::FromSeconds(3)
$history = [Collections.Generic.List[double]]::new()
$tints = [Collections.Generic.List[Windows.Media.Color]]::new()
function ConvertTo-ObserverColor($text, $fallback) {
    # The server sends #RRGGBB. Anything else is treated as unavailable.
    if ($text -notmatch '^#[0-9A-Fa-f]{6}$') { $text = $fallback }
    [Windows.Media.ColorConverter]::ConvertFromString($text)
}
$session = @{ Sequence = -1; Changed = [DateTime]::UtcNow; Pending = $null; Next = [DateTime]::MinValue; Sample = $null; Dirty = $false }
function Set-ObserverTab($color, $note) {
    if ($color -notmatch '^#[0-9A-Fa-f]{6}$') { $color = $gray }
    if ($session.Tab -ne $color) {
        $session.Tab = $color
        $brush = [Windows.Media.SolidColorBrush]::new((ConvertTo-ObserverColor $color $gray))
        $brush.Freeze()
        $ui.Tab.Background = $brush
    }
    if (!$dock.Expanded) { $ui.Tab.ToolTip = "Show Observer$note" }
}
function Add-ObserverSample($sample) {
    # Collection and history continue while collapsed. Only the tab is redrawn.
    $session.Sample = $sample
    $note = if ($sample.severity) { "  $([char]183)  $($sample.severity)" } else { '' }
    Set-ObserverTab $sample.color $note
    if ($sample.seq -and $session.Sequence -ne $sample.seq) {
        $session.Sequence = $sample.seq
        $session.Changed = [DateTime]::UtcNow
        if ($null -ne $sample.point) {
            # Each point keeps the color graded for its own sample.
            $history.Add($sample.point)
            $tints.Add((ConvertTo-ObserverColor $sample.tint $gray))
            if ($history.Count -gt 60) { $history.RemoveAt(0); $tints.RemoveAt(0) }
            $session.Dirty = $true
        }
    }
    if ($dock.Expanded) { Show-ObserverSample }
}
function Show-ObserverSample {
    $sample = $session.Sample
    if ($null -eq $sample) { return }
    $ui.Status.Text = if ($sample.paused) { 'Paused' } else { $sample.state }
    if (!$sample.seq) { return }
    if ($session.Wash -ne $sample.wash) {
        $session.Wash = $sample.wash
        $brush = $ui.Panel.Background.Clone()
        $brush.GradientStops[1].Color = ConvertTo-ObserverColor $sample.wash '#EFE5D6'
        $brush.Freeze()
        $ui.Panel.Background = $brush
    }
    if ($session.Dirty) {
        $session.Dirty = $false
        $peak = [Math]::Max(1.0, [double]($history | Measure-Object -Maximum).Maximum)
        $line = [Windows.Media.PointCollection]::new()
        $stroke = [Windows.Media.LinearGradientBrush]::new()
        $stroke.MappingMode = 'Absolute'
        $stroke.StartPoint = [Windows.Point]::new(0, 0)
        $stroke.EndPoint = [Windows.Point]::new(244, 0)
        for ($i=0; $i -lt $history.Count; $i++) {
            $x = 244.0 * $i / [Math]::Max(1, $history.Count - 1)
            $line.Add([Windows.Point]::new($x, 46 - 42*$history[$i]/$peak))
            $stroke.GradientStops.Add([Windows.Media.GradientStop]::new($tints[$i], $x / 244))
        }
        $fill = $stroke.Clone()
        $fill.Opacity = 0.12
        $stroke.Freeze(); $fill.Freeze()
        $ui.Trend.Stroke = $stroke
        $ui.Area.Fill = $fill
        $ui.Trend.Points = $line
        $area = $line.Clone()
        $area.Add([Windows.Point]::new(244,46))
        $area.Add([Windows.Point]::new(0,46))
        $ui.Area.Points = $area
    }
    if (!$sample.paused -and $sample.state -eq 'Live' -and ([DateTime]::UtcNow - $session.Changed).TotalSeconds -gt 4) {
        $ui.Status.Text = 'No updates'
    }
    foreach ($key in 'Label','Mode','Note','Detail','Rate','Unit','Cpu') {
        $ui[$key].Text = $sample.$key
    }
    $ui.Process.Text = "PID $($sample.pid)"
    $ui.Latency.Text = $sample.value
    $ui.Progress.Visibility = if ($null -eq $sample.progress) { 'Collapsed' } else { 'Visible' }
    $ui.Progress.Value = [double]$sample.progress
    $capped = if ($sample.capped) { "  $([char]183)  $($sample.capped) capped" } else { '' }
    $ui.Health.Text = "$($sample.errors) errors  $([char]183)  $($sample.lost) lost$capped"
    $ui.Health.Foreground = if ($sample.alert) { '#BE1632' } elseif ($sample.capped) { '#A3620A' } else { '#55515A' }
}
$url = "$baseUrl/peek?source=$Source"
$timer = [Windows.Threading.DispatcherTimer]::new()
$timer.Interval = [TimeSpan]::FromMilliseconds(200)
$timer.Add_Tick({
    if ($ParentPipe -and $parentDone.IsCompleted) {
        if ($Check) { $session.Error = 'Session stopped' } else { $window.Close() }
        return
    }
    if ([DateTime]::UtcNow -ge $dock.Checked) {
        # Follow resolution, taskbar and monitor changes without a system event hook.
        $dock.Checked = [DateTime]::UtcNow.AddSeconds(2)
        $screen = [Windows.Forms.Screen]::FromHandle($hwnd)
        if ($screen.DeviceName -ne $dock.Screen.DeviceName -or $screen.WorkingArea -ne $dock.Bounds) {
            Set-ObserverDock $screen $dock.Offset
        }
    }
    try {
        if ($null -eq $session.Pending -and [DateTime]::UtcNow -ge $session.Next) {
            $session.Pending = $client.GetStringAsync($url)
            $session.Next = [DateTime]::UtcNow.AddSeconds(1)
        }
        if ($session.Pending -and $session.Pending.IsCompleted) {
            $task = $session.Pending
            $session.Pending = $null
            Add-ObserverSample ($task.GetAwaiter().GetResult() | ConvertFrom-Json)
            $session.Misses = 0
        }
    } catch {
        if ($Check) { $session.Error = $_.Exception.Message }
        $ui.Status.Text = 'Offline'
        Set-ObserverTab $gray '  (offline)'
        $session.Misses = 1 + [int]$session.Misses
        if ($CloseWithServer -and $session.Misses -ge 5) { $window.Close() }
        $ui.Health.Text = 'Check server'
    }
})
$timer.Start()
# Nothing may tick against a closed window. Its screen mapping is gone.
$window.Add_Closed({ $timer.Stop(); $collapse.Stop() })
if ($NoShow) { return }
if ($Check) {
    # Exercise the same asynchronous poller and render the actual XAML offscreen.
    $frame = [Windows.Threading.DispatcherFrame]::new()
    $deadline = [DateTime]::UtcNow.AddSeconds(6)
    $timer.Add_Tick({
        if ($history.Count -ge 3 -or $session.Error -or [DateTime]::UtcNow -gt $deadline) {
            $frame.Continue = $false
        }
    })
    [Windows.Threading.Dispatcher]::PushFrame($frame)
    $timer.Stop()
    $client.Dispose()
    if ($session.Error) { throw $session.Error }
    if (!$history.Count) { throw 'No rendering data' }
    # Render the expanded state without animation.
    $dock.Expanded = $true
    $ui.Panel.Visibility = 'Visible'
    $slide.X = 0
    $ui.Arrow.RenderTransform.Angle = 180
    Show-ObserverSample
    $panel = $window.Content
    $panel.Measure([Windows.Size]::new($window.Width,600))
    $size = $panel.DesiredSize
    $panel.Arrange([Windows.Rect]::new(0,0,$window.Width,$size.Height))
    $panel.UpdateLayout()
    if ($Preview) {
        $bitmap = [Windows.Media.Imaging.RenderTargetBitmap]::new([int]($window.Width*2),[int]($size.Height*2),192,192,[Windows.Media.PixelFormats]::Pbgra32)
        $bitmap.Render($panel)
        $encoder = [Windows.Media.Imaging.PngBitmapEncoder]::new()
        $encoder.Frames.Add([Windows.Media.Imaging.BitmapFrame]::Create($bitmap))
        $stream = [IO.File]::Open($Preview,[IO.FileMode]::CreateNew)
        try { $encoder.Save($stream) } finally { $stream.Dispose() }
    }
    Write-Output "$($ui.Status.Text) $($ui.Label.Text) $($ui.Latency.Text) $($ui.Note.Text) $size samples=$($history.Count) tab=$($session.Tab) left=$($window.Left) top=$($window.Top)"
    return
}
if ($ParentPipe -and $parentDone.IsCompleted) { return }
if ($OpenDashboard) { Start-Process "$baseUrl/?source=$Source" }
try { [void]$window.ShowDialog() } finally { $timer.Stop(); $collapse.Stop(); $client.Dispose() }
