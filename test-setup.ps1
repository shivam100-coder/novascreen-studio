param([ValidateSet("x86","x64")] [string]$Arch)
$ErrorActionPreference = 'Stop'
$compiler = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Inno Setup 6\ISCC.exe'
if (!(Test-Path $compiler)) {
    choco install innosetup -y --no-progress
    if ($LASTEXITCODE -ne 0) { throw 'Cannot install Inno Setup' }
}
& $compiler "/DArch=$Arch" setup.iss
if ($LASTEXITCODE -ne 0) { throw 'Setup compilation failed' }
$folder = Join-Path $env:LOCALAPPDATA 'Programs\NovaScreen Studio'
$app = Join-Path $folder 'NovaScreen.exe'
$shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'NovaScreen Studio.lnk'
$desktop = Join-Path ([Environment]::GetFolderPath('DesktopDirectory')) 'NovaScreen Studio.lnk'
$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Novacraft.NovaScreenStudio_is1'
function Wait-ForSuccess($exe, $options) {
    $proc = Start-Process -FilePath $exe -ArgumentList $options -Wait -PassThru
    if ($proc.ExitCode -ne 0) { throw "$exe failed with $($proc.ExitCode)" }
}
if ((Test-Path $folder) -or (Test-Path $key)) { throw 'Test needs a clean account' }
$setup = (Resolve-Path "dist\NovaScreen-Setup-2.1-$Arch.exe").Path
$quiet = '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'
Wait-ForSuccess $setup "$quiet /TASKS=desktopicon"
foreach($path in @($app,$shortcut,$desktop,$key)) {
    if (!(Test-Path $path)) { throw "Missing $path" }
}
if ((Get-ItemProperty $key).DisplayVersion -ne '2.1') { throw 'Incorrect version' }
$shell = New-Object -ComObject WScript.Shell
foreach ($link in @($desktop,$shortcut)) {
    if ($shell.CreateShortcut($link).TargetPath -ne $app) { throw "Wrong shortcut target $link" }
}
Wait-ForSuccess $app '--self-test'
$keep = Join-Path $folder 'test-recording.mp4'
Set-Content $keep 'Must survive removal'
Wait-ForSuccess (Join-Path $folder 'unins000.exe') $quiet
foreach ($path in @($app,$key,$shortcut,$desktop)) {
    if (Test-Path $path) { throw "Uninstall left $path" }
}
if (!(Test-Path $keep)) { throw 'User recording deleted' }
Remove-Item $keep
Get-FileHash $setup
