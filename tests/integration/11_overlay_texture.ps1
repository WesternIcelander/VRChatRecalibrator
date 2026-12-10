# Dashboard overlay texture (step 11.2): the overlay (--test-image) creates its dashboard overlay,
# renders the static test image into its D3D11 texture and hands it to SteamVR; vrprobe opens the
# dashboard on it (ShowDashboard) and saves the image SteamVR holds (GetOverlayImageData).
# Expected: four solid quadrants, top-left red, top-right green, bottom-left blue, bottom-right white.
# Also checks the overlay log (renderer adapter, thumbnail, SetOverlayTexture ok).

. (Join-Path (Get-RepoRoot) 'tests\integration\lib\OverlayLib.ps1')
Wait-IpcStatus 20 | Out-Null
Stop-AllOverlays
Reset-OverlayImageDir

$o = Start-Overlay -TestImage
try {
    $log = Get-OverlayLogLines $o.Log
    Assert-True (@($log | Where-Object { $_ -match 'VR_Init ok' }).Count -eq 1) 'overlay: VR_Init ok'
    Assert-True (@($log | Where-Object { $_ -match 'renderer: .*test image' }).Count -eq 1) 'overlay: renderer created (test image)'
    Assert-True (@($log | Where-Object { $_ -match 'thumbnail .*thumbnail\.png: VROverlayError_None' }).Count -eq 1) "overlay: thumbnail set`n$($log -join "`n")"
    Assert-True (@($log | Where-Object { $_ -match 'SetOverlayTexture: VROverlayError_None' }).Count -ge 1) "overlay: SetOverlayTexture ok`n$($log -join "`n")"

    $shown = Show-OverlayDashboard
    Assert-True ([bool]$shown.dashboard_visible) 'dashboard visible'
    Assert-True ([bool]$shown.active_dashboard_overlay) 'our overlay is the active dashboard overlay'
    Assert-True ([bool]$shown.visible) 'overlay visible'
    Assert-True ($null -ne $shown.texture_size -and $shown.texture_size[0] -eq 1600 -and $shown.texture_size[1] -eq 1100) "texture size 1600x1100 ($($shown.texture_size -join 'x'))"

    $img = Save-OverlayImage 'test_image' $o
    Write-Host "    image: $($img.Path) ($($img.Source))"
    $expect = @(
        @{ FX = 0.25; FY = 0.25; Rgb = @(255, 0, 0); What = 'top-left red' },
        @{ FX = 0.75; FY = 0.25; Rgb = @(0, 255, 0); What = 'top-right green' },
        @{ FX = 0.25; FY = 0.75; Rgb = @(0, 0, 255); What = 'bottom-left blue' },
        @{ FX = 0.75; FY = 0.75; Rgb = @(255, 255, 255); What = 'bottom-right white' })
    foreach ($e in $expect) {
        $px = Get-PngPixel $img.Path $e.FX $e.FY
        Assert-PixelNear $px $e.Rgb 12 "$($img.Source) $($e.What)"
    }
    $px = Get-PngPixel $img.Path 0.5 0.5
    Assert-True ($px.Width -eq 1600 -and $px.Height -eq 1100) "image size 1600x1100 ($($px.Width)x$($px.Height))"

    Close-Dashboard
} finally {
    Stop-Overlay $o
}
