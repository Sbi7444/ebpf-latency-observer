# Behavior test for the retractable desktop overlay. Needs a running server with live data.
# The real cursor moves for about 15 seconds and is restored afterwards. Clicks are routed
# WPF events, so nothing outside the overlay receives input.
param(
    [Parameter(Mandatory)][ValidateRange(1,65535)][int]$Port,
    [string]$Overlay
)
$ErrorActionPreference = 'Stop'
if (!$Overlay) { $Overlay = Join-Path $PSScriptRoot 'overlay.ps1' }
. $Overlay -Port $Port -NoShow
Add-Type -Namespace ObserverTest -Name Cursor -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
[DllImport("user32.dll")] public static extern bool GetCursorPos(out System.Drawing.Point p);
'@ -ReferencedAssemblies System.Drawing
$results = [Collections.Generic.List[string]]::new()
function Assert-Observer([bool]$ok, [string]$what) {
    if (!$ok) { throw "FAIL $what (expanded=$($dock.Expanded) pinned=$($dock.Pinned) over=$($window.IsMouseOver) timer=$($collapse.IsEnabled))" }
    $results.Add("PASS $what")
}
function Wait-Observer([double]$seconds, [scriptblock]$until = { $false }) {
    # Pump the dispatcher so timers, animation and mouse messages run as in ShowDialog.
    $frame = [Windows.Threading.DispatcherFrame]::new()
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $probe = [Windows.Threading.DispatcherTimer]::new()
    $probe.Interval = [TimeSpan]::FromMilliseconds(10)
    $probe.Add_Tick({ if ((& $until) -or $clock.Elapsed.TotalSeconds -ge $seconds) { $frame.Continue = $false } })
    $probe.Start()
    [Windows.Threading.Dispatcher]::PushFrame($frame)
    $probe.Stop()
    $clock.Elapsed.TotalSeconds
}
function Move-Cursor([double]$x, [double]$y) {
    # Window coordinates in DIPs to device pixels.
    $toDevice = [Windows.Interop.HwndSource]::FromHwnd($hwnd).CompositionTarget.TransformToDevice
    $p = $toDevice.Transform([Windows.Point]::new($window.Left + $x, $window.Top + $y))
    [void][ObserverTest.Cursor]::SetCursorPos([int]$p.X, [int]$p.Y)
    [void](Wait-Observer 0.25)
}
function Click($button) {
    $button.RaiseEvent([Windows.RoutedEventArgs]::new([Windows.Controls.Primitives.ButtonBase]::ClickEvent))
}
$onPanel = { Move-Cursor 120 120 }
$onTab = { Move-Cursor 289 32 }
$away = { Move-Cursor -160 140 }
$start = [Drawing.Point]::Empty
[void][ObserverTest.Cursor]::GetCursorPos([ref]$start)
$closed = $false
$window.Add_Closed({ $script:closed = $true })
try {
    $window.Show()
    [void](Wait-Observer 8 { $history.Count -ge 2 })
    Assert-Observer ($history.Count -ge 2) "live samples arrive ($($history.Count))"

    foreach ($screen in [Windows.Forms.Screen]::AllScreens) {
        Set-ObserverDock $screen 48
        [void](Wait-Observer 0.1)
        $toDevice = [Windows.Interop.HwndSource]::FromHwnd($hwnd).CompositionTarget.TransformToDevice
        $right = $toDevice.Transform([Windows.Point]::new($window.Left + $window.Width, $window.Top))
        $bottom = $toDevice.Transform([Windows.Point]::new(0, $window.Top + $window.ActualHeight)).Y
        Assert-Observer ([Math]::Abs($right.X - $screen.WorkingArea.Right) -le 1 -and $bottom -le $screen.WorkingArea.Bottom + 1) `
            "docked to right edge of $($screen.DeviceName) $($screen.Bounds.Width)x$($screen.Bounds.Height) scale $($toDevice.M11)"
    }
    Set-ObserverDock ([Windows.Forms.Screen]::PrimaryScreen) 48

    Assert-Observer (!$dock.Expanded -and $ui.Panel.Visibility -eq 'Hidden' -and $slide.X -eq $panelWidth) 'starts collapsed'
    $color = $session.Sample.color
    Assert-Observer ($session.Tab -eq $(if ($color -match '^#[0-9A-F]{6}$') { $color } else { $gray })) "tab uses sample color $($session.Tab)"
    Assert-Observer ($ui.Tab.Background.Color.ToString() -eq "#FF$($session.Tab.Substring(1))") 'tab brush matches grade'

    $seen = $history.Count
    [void](Wait-Observer 2.5)
    Assert-Observer ($history.Count -gt $seen -and $ui.Latency.Text -eq [string][char]0x2014) "collapsed panel keeps collecting ($seen -> $($history.Count)) without rendering"

    & $onTab
    Assert-Observer $window.IsMouseOver 'tab is hit-testable'
    & $onPanel
    Assert-Observer (!$window.IsMouseOver) 'transparent area passes the mouse through while collapsed'

    & $onTab
    Click $ui.Tab
    $took = Wait-Observer 1 { $slide.X -eq 0 }
    Assert-Observer ($dock.Expanded -and $slide.X -eq 0 -and $took -lt 0.4) ("arrow expands left in {0:N0} ms" -f (1000*$took))
    Assert-Observer ($ui.Latency.Text -ne [string][char]0x2014 -and $ui.Arrow.RenderTransform.Angle -eq 180) "expanded panel renders $($ui.Latency.Text)"

    & $onPanel
    [void](Wait-Observer 1.6)
    Assert-Observer ($dock.Expanded -and $window.Opacity -eq 1) 'hover keeps panel open'

    & $away
    $took = Wait-Observer 3 { !$dock.Expanded }
    Assert-Observer (!$dock.Expanded -and $took -ge 0.7 -and $took -le 1.4) ("collapses {0:N0} ms after leaving" -f (1000*($took + 0.25)))
    [void](Wait-Observer 1 { $ui.Panel.Visibility -eq 'Hidden' })
    Assert-Observer ($ui.Panel.Visibility -eq 'Hidden' -and $window.IsVisible -and !$closed) 'collapse hides panel and keeps window'

    & $onTab
    Click $ui.Tab
    & $onPanel
    & $away
    [void](Wait-Observer 0.4)
    & $onPanel
    [void](Wait-Observer 1.5)
    Assert-Observer $dock.Expanded 'returning cursor cancels collapse'

    Click $ui.Pin
    & $away
    [void](Wait-Observer 2)
    Assert-Observer ($dock.Pinned -and $dock.Expanded) 'pin disables automatic collapse'
    Click $ui.Pin
    $took = Wait-Observer 3 { !$dock.Expanded }
    Assert-Observer (!$dock.Pinned -and !$dock.Expanded -and $took -le 1.4) ("unpin restores collapse after {0:N0} ms" -f (1000*$took))

    & $onTab
    Click $ui.Tab
    [void](Wait-Observer 0.5)
    Click $ui.Tab
    [void](Wait-Observer 0.5)
    Assert-Observer (!$dock.Expanded -and !$closed) 'arrow collapses manually'

    $seen = $session.Sequence
    [void](Wait-Observer 2.5)
    Assert-Observer ($session.Sequence -gt $seen) 'polling continues after collapse'

    Click $ui.Tab
    [void](Wait-Observer 0.5)
    Click $ui.ExitButton
    [void](Wait-Observer 1 { $closed })
    Assert-Observer $closed 'close button closes the overlay'
} finally {
    [void][ObserverTest.Cursor]::SetCursorPos($start.X, $start.Y)
    $timer.Stop(); $collapse.Stop(); $client.Dispose()
    if (!$closed) { $window.Close() }
    $results | ForEach-Object { Write-Output $_ }
}
