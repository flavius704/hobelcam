# SPDX-License-Identifier: EUPL-1.2
# Installs the fonts of the folders given, for the tests that measure letters. Windows brings neither
# of the two families. Nothing of this goes into the program.
param([Parameter(Mandatory)][string[]] $Folders)
$ErrorActionPreference = 'Stop'

Add-Type -Namespace Hobel -Name Fonts -MemberDefinition @'
[DllImport("gdi32.dll", CharSet = CharSet.Unicode)]
public static extern int AddFontResourceW(string file);
'@

$list = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Fonts'
foreach ($file in Get-ChildItem -Path $Folders -Filter *.ttf -Recurse) {
    $place = Join-Path "$env:SystemRoot\Fonts" $file.Name
    Copy-Item $file.FullName $place
    New-ItemProperty -Path $list -Name "$($file.BaseName) (TrueType)" -Value $file.Name -Force | Out-Null
    if ([Hobel.Fonts]::AddFontResourceW($place) -eq 0) { throw "$($file.Name) could not be installed" }
}

# Asked in a new process, as the tests will be.
$names = powershell -NoProfile -Command {
    Add-Type -AssemblyName System.Drawing
    (New-Object System.Drawing.Text.InstalledFontCollection).Families.Name
}
foreach ($family in 'Noto Sans', 'DejaVu Sans', 'DejaVu Serif') {
    if ($names -notcontains $family) { throw "$family is not there" }
}
