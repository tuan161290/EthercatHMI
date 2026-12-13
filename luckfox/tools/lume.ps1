<#
  Build the Luckfox Lume app on the NAS's SDK container and put it on the board.

    luckfox\tools\lume.ps1 build             # sources -> NAS container lume-build -> D:\esp\build\ehmi_lume\ehmi
    luckfox\tools\lume.ps1 deploy            # that file -> board /opt/ehmi, init script, restart
    luckfox\tools\lume.ps1 all               # both
    luckfox\tools\lume.ps1 log               # last lines of the board's /var/log/ehmi.log
    luckfox\tools\lume.ps1 cmd "topo"        # one console command on the board

  -Nas root@192.168.31.254 (TrueNAS with the Docker container), -Board root@<board IP>.
  ssh/scp are Windows OpenSSH: they use your keys in ~\.ssh, or ask for the password.
  'deploy' also deletes the Luckfox LVGL demo (/usr/bin/luckfox_lvgl_demo and its init script
  /etc/init.d/S71lvgl_launcher): both would draw on /dev/fb0, the HMI runs alone. 'deploy -Restore'
  only removes the HMI's init script; the demo comes back from a backup copy (tar with its paths,
  e.g. D:\esp\backup\lume\luckfox_lvgl_demo_2026-12-13.tgz) or a new firmware image.
#>
param(
    [Parameter(Position = 0)][ValidateSet('build', 'deploy', 'all', 'log', 'cmd')][string]$Action = 'all',
    [Parameter(Position = 1)][string]$Command = '',
    [string]$Nas = 'root@192.168.31.254',
    [string]$Container = 'lume-build',
    [string]$Board = 'root@192.168.249.78',
    [string]$Out = '',
    [switch]$Restore
)
$ErrorActionPreference = 'Stop'
$Repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $Out) {
    $drive = if (Test-Path 'D:\esp') { 'D:' } else { 'C:' }
    $Out = "$drive\esp\build\ehmi_lume"
}
New-Item -ItemType Directory -Force $Out | Out-Null
$Bin = Join-Path $Out 'ehmi'

function Invoke-Checked([string]$exe, [string[]]$argv) {
    & $exe @argv
    if ($LASTEXITCODE -ne 0) { throw "$exe failed ($LASTEXITCODE)" }
}

function Build-Lume {
    $lvgl = 'firmware/apps/general/managed_components/lvgl__lvgl'
    if (-not (Test-Path (Join-Path $Repo "$lvgl\lvgl.h"))) {
        throw "LVGL 9.6 missing in ${lvgl}: build the ESP General App once (it downloads it)"
    }
    $tgz = Join-Path $Out 'ehmi-src.tgz'
    Write-Host "Packing sources..."
    Invoke-Checked "$env:SystemRoot\System32\tar.exe" @('-czf', $tgz, '-C', $Repo,
        '--exclude=*/docs', '--exclude=*/demos', '--exclude=*/examples', '--exclude=*/tests',
        '--exclude=*/scripts', '--exclude=*/.git', '--exclude=*/__pycache__',
        'luckfox', 'firmware/components', $lvgl)
    Write-Host ("Sending {0:N1} MB to {1}..." -f ((Get-Item $tgz).Length / 1MB), $Nas)
    Invoke-Checked scp @('-q', $tgz, "${Nas}:/tmp/ehmi-src.tgz")
    $remote = @"
set -e
docker cp /tmp/ehmi-src.tgz ${Container}:/work/ehmi-src.tgz
docker exec ${Container} bash -c 'rm -rf /work/ehmi-src && mkdir -p /work/ehmi-src && tar xzf /work/ehmi-src.tgz -C /work/ehmi-src && bash /work/ehmi-src/luckfox/tools/build_in_container.sh /work/ehmi-src /work/ehmi-build'
docker cp ${Container}:/work/ehmi-build/ehmi.stripped /tmp/ehmi
"@
    Write-Host "Building in $Container..."
    Invoke-Checked ssh @($Nas, ($remote -replace "`r", ''))
    Invoke-Checked scp @('-q', "${Nas}:/tmp/ehmi", $Bin)
    Write-Host "Built: $Bin ($([math]::Round((Get-Item $Bin).Length / 1KB)) KB)"
}

function Deploy-Lume {
    if ($Restore) {
        Invoke-Checked ssh @($Board, '/etc/init.d/S90ehmi stop; rm -f /etc/init.d/S90ehmi; echo "HMI removed; the Luckfox demo was deleted by deploy: unpack its backup (tar xzf ... -C /) and reboot"')
        return
    }
    if (-not (Test-Path $Bin)) { throw "$Bin missing: run 'build' first" }
    Write-Host "Copying to $Board..."
    Invoke-Checked ssh @($Board, 'mkdir -p /opt/ehmi')
    Invoke-Checked scp @('-q', $Bin, "${Board}:/opt/ehmi/ehmi.new")
    Invoke-Checked scp @('-q', (Join-Path $Repo 'luckfox\rootfs\S90ehmi'), "${Board}:/etc/init.d/S90ehmi")
    Invoke-Checked scp @('-q', (Join-Path $Repo 'luckfox\rootfs\ehmi-cmd'), "${Board}:/usr/bin/ehmi-cmd")
    $remote = @'
set -e
chmod +x /opt/ehmi/ehmi.new /etc/init.d/S90ehmi /usr/bin/ehmi-cmd
/etc/init.d/S90ehmi stop || true
# the Luckfox LVGL demo draws on the same frame buffer: deleted, the HMI runs alone
killall luckfox_lvgl_demo 2>/dev/null || true
rm -f /etc/init.d/S71lvgl_launcher /usr/bin/luckfox_lvgl_demo
mv -f /opt/ehmi/ehmi.new /opt/ehmi/ehmi
sync
/etc/init.d/S90ehmi start
sleep 3
tail -n 30 /var/log/ehmi.log
'@
    Invoke-Checked ssh @($Board, ($remote -replace "`r", ''))
}

switch ($Action) {
    'build' { Build-Lume }
    'deploy' { Deploy-Lume }
    'all' { Build-Lume; Deploy-Lume }
    'log' { Invoke-Checked ssh @($Board, 'tail -n 60 /var/log/ehmi.log') }
    'cmd' { Invoke-Checked ssh @($Board, "ehmi-cmd $Command") }
}
