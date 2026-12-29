# Creates the MSI with Windows' own installer engine, so no extra tools are needed.
param($Folder, $Dll, $Version, $Manufacturer, $Architecture, $Output)
$ErrorActionPreference = 'Stop'

$work = Join-Path $Folder 'msi-temp'
New-Item -ItemType Directory -Force $work | Out-Null
$ddf = "$work\files.ddf"
@"
.OPTION EXPLICIT
.Set CabinetNameTemplate=files.cab
.Set DiskDirectory1=$work
.Set Cabinet=on
.Set Compress=on
.Set MaxDiskSize=0
.Set RptFileName=nul
.Set InfFileName=nul
"$Folder\HijriCalendar.exe" LoaderExe
"$Folder\$Dll" PayloadDll
"@ | Out-File $ddf -Encoding default
& makecab.exe /F $ddf | Out-Null
if ($LASTEXITCODE) { throw 'Creating the cabinet failed' }

if (Test-Path $Output) { Remove-Item $Output }
$installer = New-Object -ComObject WindowsInstaller.Installer
function Invoke-Com($Object, $Name, $Arguments, $Kind = 'InvokeMethod') {
    $Object.GetType().InvokeMember($Name, $Kind, $null, $Object, $Arguments)
}
$db = Invoke-Com $installer OpenDatabase @($Output, 3)

function Invoke-Sql([string]$Sql, [object[]]$Values) {
    $view = Invoke-Com $db OpenView @($Sql)
    if ($null -ne $Values) {
        $record = Invoke-Com $installer CreateRecord @($Values.Count)
        for ($i = 0; $i -lt $Values.Count; $i++) {
            $value = $Values[$i]
            if ($null -eq $value) { continue }
            if ($value -is [int]) { [void](Invoke-Com $record IntegerData @(($i + 1), $value) 'SetProperty') }
            else { [void](Invoke-Com $record StringData @(($i + 1), [string]$value) 'SetProperty') }
        }
        [void](Invoke-Com $view Execute @($record))
    } else { [void](Invoke-Com $view Execute $null) }
    [void](Invoke-Com $view Close $null)
}
# Column types: s = text, i = short number, l = long number; * = key, ? = optional.
function Add-Table([string]$Name, [string[]]$Columns, [object[]]$Rows) {
    $definitions = @(); $keys = @(); $names = @()
    foreach ($column in $Columns) {
        $n, $type = $column.Split(':')
        $sql = switch -Regex ($type) { '^s(\d+)' { "CHAR($($Matches[1]))" } '^i' { 'SHORT' } '^l' { 'LONG' } }
        if ($type -notmatch '\?') { $sql += ' NOT NULL' }
        if ($type -match '~') { $sql += ' LOCALIZABLE' }
        $definitions += "``$n`` $sql"; $names += "``$n``"
        if ($type -match '\*') { $keys += "``$n``" }
    }
    Invoke-Sql "CREATE TABLE ``$Name`` ($($definitions -join ', ') PRIMARY KEY $($keys -join ', '))"
    foreach ($row in $Rows) {
        $row += @($null) * ($Columns.Count - $row.Count)  # Columns left out at the end are empty.
        $marks = (@('?') * $Columns.Count) -join ', '
        try { Invoke-Sql "INSERT INTO ``$Name`` ($($names -join ', ')) VALUES ($marks)" $row }
        catch { throw "Table $Name, row '$($row -join '|')': $($_.Exception.InnerException.Message)" }
    }
}

$productCode = [guid]::NewGuid().ToString('B').ToUpper()
$upgradeCode = '{6E0B7C52-3B0D-4C55-9A5E-5B1D0C6F7A21}'

Add-Table Property @('Property:s72*', 'Value:s0~') @(
    , @('ProductCode', $productCode)
    , @('ProductName', 'Hijri Calendar')
    , @('ProductVersion', $Version)
    , @('ProductLanguage', '1033')
    , @('Manufacturer', $Manufacturer)
    , @('UpgradeCode', $upgradeCode)
    , @('SecureCustomProperties', 'OLDERFOUND;PCTYPE')
    # "Just me" unless the user picks otherwise.
    , @('ALLUSERS', '2')
    , @('MSIINSTALLPERUSER', '1')
    , @('SCOPE', 'user')
    , @('ARPNOMODIFY', '1')
    # The DLL can stay loaded in Windows until the next sign-in; that's fine.
    , @('MSIRESTARTMANAGERCONTROL', 'Disable')
    , @('REBOOT', 'ReallySuppress')
    , @('DefaultUIFont', 'Normal')
    , @('ErrorDialog', 'ErrorDlg'))

Add-Table Directory @('Directory:s72*', 'Directory_Parent:s72?', 'DefaultDir:s255~') @(
    , @('TARGETDIR', $null, 'SourceDir')
    , @('ProgramFiles64Folder', 'TARGETDIR', '.')
    , @('LocalAppDataFolder', 'TARGETDIR', '.')
    , @('INSTALLDIR', 'ProgramFiles64Folder', 'HIJRIC~1|HijriCalendar')
    , @('DATADIR', 'LocalAppDataFolder', 'HIJRIC~1|HijriCalendar'))

# 256 = 64-bit component.
Add-Table Component @('Component:s72*', 'ComponentId:s38?', 'Directory_:s72', 'Attributes:i', 'Condition:s255?', 'KeyPath:s72?') @(
    , @('Loader', '{0C4E9B0E-52C5-4C0B-8A0A-0B6E6C1E7D11}', 'INSTALLDIR', 256, $null, 'LoaderExe')
    , @('Payload', [guid]::NewGuid().ToString('B').ToUpper(), 'INSTALLDIR', 256, $null, 'PayloadDll'))
Add-Table File @('File:s72*', 'Component_:s72', 'FileName:s255~', 'FileSize:l', 'Version:s72?', 'Language:s20?', 'Attributes:i?', 'Sequence:i') @(
    , @('LoaderExe', 'Loader', 'HIJRIC~1.EXE|HijriCalendar.exe', [int](Get-Item "$Folder\HijriCalendar.exe").Length, "$Version.0", '1033', 512, 1)
    , @('PayloadDll', 'Payload', "HIJRIC~1.DLL|$Dll", [int](Get-Item "$Folder\$Dll").Length, "$Version.0", '1033', 512, 2))
Add-Table Media @('DiskId:i*', 'LastSequence:i', 'DiskPrompt:s64?~', 'Cabinet:s255?', 'VolumeLabel:s32?', 'Source:s72?') @(, @(1, 2, $null, '#files.cab', $null, $null))
Add-Table Feature @('Feature:s38*', 'Feature_Parent:s38?', 'Title:s64?~', 'Description:s255?~', 'Display:i?', 'Level:i', 'Directory_:s72?', 'Attributes:i') @(, @('Main', $null, 'Hijri Calendar', $null, 1, 1, $null, 0))
Add-Table FeatureComponents @('Feature_:s38*', 'Component_:s72*') @(@('Main', 'Loader'), @('Main', 'Payload'))
# Root -1: the current user, or the whole PC for an all-users install.
Add-Table Registry @('Registry:s72*', 'Root:i', 'Key:s255~', 'Name:s255?~', 'Value:s0?~', 'Component_:s72') @(
    , @('StartAtSignIn', -1, 'Software\Microsoft\Windows\CurrentVersion\Run', 'HijriCalendar', '"[#LoaderExe]"', 'Loader'))
Add-Table RemoveFile @('FileKey:s72*', 'Component_:s72', 'FileName:s255?~', 'DirProperty:s72', 'InstallMode:i') @(
    , @('RemoveLog', 'Loader', 'HIJRIC~1.LOG|HijriCalendar.log', 'DATADIR', 2)
    , @('RemoveDataFolder', 'Loader', $null, 'DATADIR', 2)
    , @('RemoveFolder', 'Loader', $null, 'INSTALLDIR', 2))
Add-Table Upgrade @('UpgradeCode:s38*', 'VersionMin:s20?*', 'VersionMax:s20?*', 'Language:s255?*', 'Attributes:l*', 'Remove:s255?', 'ActionProperty:s72') @(
    , @($upgradeCode, '0.0.0', $Version, $null, 256, $null, 'OLDERFOUND'))

Add-Table CustomAction @('Action:s72*', 'Type:i', 'Source:s72?', 'Target:s255?') @(
    , @('SetFolderForMe', 51, 'INSTALLDIR', '[LocalAppDataFolder]Programs\HijriCalendar\')
    , @('SetFolderForAll', 51, 'INSTALLDIR', '[ProgramFiles64Folder]HijriCalendar\')
    , @('StopApp', 82, 'LoaderExe', '--stop')
    , @('StartApp', 210, 'LoaderExe', $null))
# Windows would let the x64 version install on ARM64 PCs, where it can't work.
$pcType = @{ arm64 = 'ARM64'; x64 = 'AMD64' }[$Architecture]
Add-Table AppSearch @('Property:s72*', 'Signature_:s72*') @(, @('PCTYPE', 'PcType'))
Add-Table RegLocator @('Signature_:s72*', 'Root:i', 'Key:s255', 'Name:s255?', 'Type:i?') @(
    , @('PcType', 2, 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment', 'PROCESSOR_ARCHITECTURE', 18))
Add-Table Signature @('Signature:s72*', 'FileName:s255', 'MinVersion:s20?', 'MaxVersion:s20?', 'MinSize:l?', 'MaxSize:l?', 'MinDate:l?', 'MaxDate:l?', 'Languages:s255?') @()  # Must exist.
Add-Table LaunchCondition @('Condition:s255*', 'Description:s255~') @(
    , @("Installed OR PCTYPE=""$pcType""", 'This version is for PCs with a different processor. Please download the other one.'))
$sequence = 'Action:s72*', 'Condition:s255?', 'Sequence:i?'
Add-Table InstallExecuteSequence $sequence @(
    , @('FindRelatedProducts', $null, 200)
    , @('AppSearch', $null, 100)
    , @('LaunchConditions', $null, 150)
    , @('CostInitialize', $null, 800)
    , @('SetFolderForMe', 'NOT Installed AND MSIINSTALLPERUSER=1', 850)
    , @('SetFolderForAll', 'NOT Installed AND NOT MSIINSTALLPERUSER', 851)
    , @('FileCost', $null, 900)
    , @('CostFinalize', $null, 1000)
    , @('StopApp', 'REMOVE="ALL"', 1350)
    , @('InstallValidate', $null, 1400)
    , @('RemoveExistingProducts', $null, 1450)
    , @('InstallInitialize', $null, 1500)
    , @('ProcessComponents', $null, 1600)
    , @('UnpublishFeatures', $null, 1800)
    , @('RemoveRegistryValues', $null, 2600)
    , @('RemoveFiles', $null, 3500)
    , @('InstallFiles', $null, 4000)
    , @('WriteRegistryValues', $null, 5000)
    , @('RegisterUser', $null, 6000)
    , @('RegisterProduct', $null, 6100)
    , @('PublishFeatures', $null, 6300)
    , @('PublishProduct', $null, 6400)
    , @('InstallFinalize', $null, 6600)
    , @('StartApp', 'NOT REMOVE', 6700))
Add-Table InstallUISequence $sequence @(
    , @('FatalErrorDlg', $null, -3)
    , @('UserExitDlg', $null, -2)
    , @('DoneDlg', $null, -1)
    , @('AppSearch', $null, 100)
    , @('LaunchConditions', $null, 150)
    , @('CostInitialize', $null, 800)
    , @('FileCost', $null, 900)
    , @('CostFinalize', $null, 1000)
    , @('ScopeDlg', 'NOT Installed', 1200)
    , @('ProgressDlg', $null, 1280)
    , @('ExecuteAction', $null, 1300))

Add-Table TextStyle @('TextStyle:s72*', 'FaceName:s32', 'Size:i', 'Color:l?', 'StyleBits:i?') @(
    , @('Normal', 'Segoe UI', 9, $null, 0)
    , @('Title', 'Segoe UI Semibold', 13, $null, 0))
Add-Table Dialog @('Dialog:s72*', 'HCentering:i', 'VCentering:i', 'Width:i', 'Height:i', 'Attributes:l?', 'Title:s128?~', 'Control_First:s50', 'Control_Default:s50?', 'Control_Cancel:s50?') @(
    , @('ScopeDlg', 50, 50, 300, 170, 7, '[ProductName] Setup', 'Install', 'Install', 'Cancel')
    , @('ProgressDlg', 50, 50, 300, 110, 5, '[ProductName] Setup', 'Cancel', 'Cancel', 'Cancel')
    , @('DoneDlg', 50, 50, 300, 150, 7, '[ProductName] Setup', 'Close', 'Close', 'Close')
    , @('UserExitDlg', 50, 50, 300, 110, 7, '[ProductName] Setup', 'Close', 'Close', 'Close')
    , @('FatalErrorDlg', 50, 50, 300, 110, 7, '[ProductName] Setup', 'Close', 'Close', 'Close')
    , @('ErrorDlg', 50, 50, 300, 120, 65543, '[ProductName] Setup', 'ErrorText', $null, $null))
$text = 196611  # Visible, enabled, transparent, no "&" shortcuts.
$rows = @(
    , @('ScopeDlg', 'Title', 'Text', 15, 12, 270, 20, $text, $null, '{\Title}Install Hijri Calendar', $null)
    , @('ScopeDlg', 'Info', 'Text', 15, 34, 270, 24, $text, $null, 'Adds Hijri dates to the Windows calendar. Who should be able to use it on this PC?', $null)
    , @('ScopeDlg', 'Scope', 'RadioButtonGroup', 15, 64, 270, 52, 3, 'SCOPE', $null, 'Install')
    , @('ScopeDlg', 'Install', 'PushButton', 165, 142, 58, 18, 3, $null, '&Install', 'Cancel')
    , @('ScopeDlg', 'Cancel', 'PushButton', 228, 142, 58, 18, 3, $null, 'Cancel', 'Scope')
    , @('ProgressDlg', 'Title', 'Text', 15, 12, 270, 20, $text, $null, '{\Title}Working on it', $null)
    , @('ProgressDlg', 'Bar', 'ProgressBar', 15, 45, 270, 10, 65537, $null, $null, $null)
    , @('ProgressDlg', 'Cancel', 'PushButton', 228, 82, 58, 18, 3, $null, 'Cancel', $null)
    , @('DoneDlg', 'Title', 'Text', 15, 12, 270, 20, $text, $null, '{\Title}Hijri Calendar is ready', $null)
    , @('DoneDlg', 'Info', 'Text', 15, 38, 270, 70, $text, $null, "To choose it, open Settings > Time & language > Date & time, and set ""Show additional calendars in the taskbar"" to Hijri (Umm al-Qura).", $null)
    , @('DoneDlg', 'Close', 'PushButton', 228, 122, 58, 18, 3, $null, 'Close', $null)
    , @('UserExitDlg', 'Title', 'Text', 15, 12, 270, 20, $text, $null, '{\Title}Setup was cancelled', $null)
    , @('UserExitDlg', 'Info', 'Text', 15, 38, 270, 30, $text, $null, 'Nothing was changed.', $null)
    , @('UserExitDlg', 'Close', 'PushButton', 228, 82, 58, 18, 3, $null, 'Close', $null)
    , @('FatalErrorDlg', 'Title', 'Text', 15, 12, 270, 20, $text, $null, '{\Title}Setup didn''t finish', $null)
    , @('FatalErrorDlg', 'Info', 'Text', 15, 38, 270, 30, $text, $null, 'Something went wrong, and any changes were undone.', $null)
    , @('FatalErrorDlg', 'Close', 'PushButton', 228, 82, 58, 18, 3, $null, 'Close', $null)
    , @('ErrorDlg', 'ErrorText', 'Text', 15, 12, 270, 65, $text, $null, $null, $null))
$events = @(
    , @('ScopeDlg', 'Install', '[ALLUSERS]', '2', 'SCOPE="user"', 1)
    , @('ScopeDlg', 'Install', '[MSIINSTALLPERUSER]', '1', 'SCOPE="user"', 2)
    , @('ScopeDlg', 'Install', '[ALLUSERS]', '1', 'SCOPE="machine"', 3)
    , @('ScopeDlg', 'Install', '[MSIINSTALLPERUSER]', '{}', 'SCOPE="machine"', 4)
    , @('ScopeDlg', 'Install', 'EndDialog', 'Return', '1', 5)
    , @('ScopeDlg', 'Cancel', 'EndDialog', 'Exit', '1', 1)
    , @('ProgressDlg', 'Cancel', 'EndDialog', 'Exit', '1', 1)
    , @('DoneDlg', 'Close', 'EndDialog', 'Return', '1', 1)
    , @('UserExitDlg', 'Close', 'EndDialog', 'Exit', '1', 1)
    , @('FatalErrorDlg', 'Close', 'EndDialog', 'Exit', '1', 1))
# Windows shows whichever of these buttons fit the error, all in one place.
foreach ($b in @('A', 'Abort', 'ErrorAbort'), @('C', 'Cancel', 'ErrorCancel'), @('I', 'Ignore', 'ErrorIgnore'), @('N', 'No', 'ErrorNo'), @('O', 'OK', 'ErrorOk'), @('R', 'Retry', 'ErrorRetry'), @('Y', 'Yes', 'ErrorYes')) {
    $rows += , @('ErrorDlg', $b[0], 'PushButton', 120, 92, 58, 18, 3, $null, $b[1], $null)
    $events += , @('ErrorDlg', $b[0], 'EndDialog', $b[2], '1', 1)
}
Add-Table Control @('Dialog_:s72*', 'Control:s50*', 'Type:s20', 'X:i', 'Y:i', 'Width:i', 'Height:i', 'Attributes:l?', 'Property:s50?', 'Text:s0?~', 'Control_Next:s50?', 'Help:s50?~') $rows
Add-Table ControlEvent @('Dialog_:s72*', 'Control_:s50*', 'Event:s50*', 'Argument:s255*', 'Condition:s255?*', 'Ordering:i?') $events
Add-Table EventMapping @('Dialog_:s72*', 'Control_:s50*', 'Event:s50*', 'Attribute:s50') @(, @('ProgressDlg', 'Bar', 'SetProgress', 'Progress'))
Add-Table RadioButton @('Property:s72*', 'Order:i*', 'Value:s64', 'X:i', 'Y:i', 'Width:i', 'Height:i', 'Text:s64?~', 'Help:s50?') @(
    , @('SCOPE', 1, 'user', 0, 2, 268, 18, 'Just &me (no administrator needed)', $null)
    , @('SCOPE', 2, 'machine', 0, 26, 268, 18, '&Everyone on this PC (needs an administrator)', $null))

# Embed the files.
$view = Invoke-Com $db OpenView @('INSERT INTO `_Streams` (`Name`, `Data`) VALUES (?, ?)')
$record = Invoke-Com $installer CreateRecord @(2)
[void](Invoke-Com $record StringData @(1, 'files.cab') 'SetProperty')
[void](Invoke-Com $record SetStream @(2, "$work\files.cab"))
[void](Invoke-Com $view Execute @($record))
[void](Invoke-Com $view Close $null)

$info = Invoke-Com $db SummaryInformation @(20) 'GetProperty'
$summary = @{ 1 = 1252; 2 = 'Installation Database'; 3 = 'Hijri Calendar'; 4 = $Manufacturer; 7 = "$(@{ arm64 = 'Arm64'; x64 = 'x64' }[$Architecture]);1033"; 9 = [guid]::NewGuid().ToString('B').ToUpper(); 14 = 500; 15 = 2; 18 = 'Hijri Calendar build script'; 19 = 2 }
foreach ($id in $summary.Keys) { [void](Invoke-Com $info Property @([int]$id, $summary[$id]) 'SetProperty') }
[void](Invoke-Com $info Persist $null)
[void](Invoke-Com $db Commit $null)
foreach ($o in $info, $record, $view, $db, $installer) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($o) }
[GC]::Collect(); [GC]::WaitForPendingFinalizers()
Remove-Item $work -Recurse -Force
