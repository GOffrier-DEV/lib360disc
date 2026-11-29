param(
    [ValidateSet('Debug', 'Release')] [string]$Configuration = 'Release',
    [switch]$VideoPerfLogging,
    [string]$BearSslRoot = (Join-Path $PSScriptRoot 'deps\bearssl'),
    [string]$RxdkRoot = 'C:\Program Files\RXDK-360',
    [string]$MSBuild = 'C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe',
    [switch]$PlaybackLibrary,
    [switch]$DiscInfo,
    [string]$FfmpegBuildDir = (Join-Path $PSScriptRoot 'build\ffmpeg-rxdk-altivec'),
    [switch]$CdPlaybackExample,
    [switch]$CdExtractOnly,
    [switch]$DvdExamples,
    [switch]$PackageSdk
)

$ErrorActionPreference = 'Stop'
if (-not ($DiscInfo -or $CdExtractOnly)) { $PlaybackLibrary = $true }
if ($CdExtractOnly -and ($DiscInfo -or $PlaybackLibrary -or $CdPlaybackExample -or $DvdExamples -or $PackageSdk)) {
    throw 'Use -CdExtractOnly by itself.'
}
if (($DvdExamples -or $PackageSdk) -and -not $PlaybackLibrary) {
    throw 'Build -DiscInfo for this configuration, then use -PlaybackLibrary with -DvdExamples or -PackageSdk.'
}
if ($DiscInfo -and $PlaybackLibrary) {
    throw 'Choose either -DiscInfo or -PlaybackLibrary.'
}
$RxdkRoot = [IO.Path]::GetFullPath($RxdkRoot)
$clangRoot = Join-Path $RxdkRoot 'bin\clang'
$clang = Join-Path $clangRoot 'bin\clang.exe'
$ar = Join-Path $clangRoot 'bin\llvm-ar.exe'
$rxdkLib = Join-Path $RxdkRoot 'lib\xbox'
$output = Join-Path $PSScriptRoot "build\$Configuration"
if (($CdPlaybackExample -or $DvdExamples -or $PackageSdk) -and (-not $PlaybackLibrary -or
    -not (Test-Path (Join-Path $output 'lib360disc-cdda.a')) -or
    -not (Test-Path (Join-Path $output 'lib360disc-drive.a')))) {
    throw 'Build -DiscInfo for this configuration before building the playback examples or package.'
}
$libraryProject = Join-Path $PSScriptRoot 'lib360disc-deps.vcxproj'
$dvdLibrary = Join-Path $output 'libdvd360.a'
$dvdObjects = Join-Path $PSScriptRoot "build\obj\$Configuration-dvd-libs"
$bearSslLibrary = Join-Path $PSScriptRoot 'build\libbearssl360.a'
$bearSslObjects = Join-Path $PSScriptRoot 'build\obj\bearssl'
$runtime = Join-Path $PSScriptRoot "build\runtime"
$helperObjects = Join-Path $runtime 'helper-objects'
$helperLib = Join-Path $runtime 'xdk-compiler-helpers.lib'
$project = Join-Path $PSScriptRoot 'lib360disc.vcxproj'
$deviceSource = Join-Path $dvdObjects 'device_xbox360.c'
$dvdDebug = if ($Configuration -eq 'Debug') { 'true' } else { 'false' }
$ffmpegBuild = [IO.Path]::GetFullPath($FfmpegBuildDir)
if (-not $DiscInfo) {
    $BearSslRoot = [IO.Path]::GetFullPath($BearSslRoot)
    if (-not $CdExtractOnly -and -not (Test-Path (Join-Path $BearSslRoot 'src\inner.h'))) {
        throw 'Set -BearSslRoot to the BearSSL source directory (containing inc and src).'
    }
    $ffmpegLibraries = if ($CdExtractOnly) { 'avformat', 'avcodec', 'swresample', 'avutil' }
                       else { 'avformat', 'avcodec', 'avfilter', 'swresample', 'avutil' }
    foreach ($lib in $ffmpegLibraries) {
        if (-not (Test-Path "$ffmpegBuild\lib$lib\lib$lib.a")) {
            throw 'Build FFmpeg from WSL first; see docs/ffmpeg-rxdk.md.'
        }
    }
    if (($CdPlaybackExample -or $CdExtractOnly) -and
        (-not (Select-String -Path "$ffmpegBuild\config_components.h" -Pattern '^#define CONFIG_FLAC_ENCODER 1$' -Quiet) -or
         -not (Select-String -Path "$ffmpegBuild\config_components.h" -Pattern '^#define CONFIG_FLAC_MUXER 1$' -Quiet))) {
        throw 'Reconfigure and rebuild FFmpeg with tools/configure-ffmpeg-rxdk.sh for FLAC extraction.'
    }
}
$ffmpegProperties = @("/p:FfmpegBuildDir=$ffmpegBuild",
    "/p:FfmpegSourceDir=$(Join-Path $PSScriptRoot 'deps\ffmpeg')")
$videoPerfProperty = if ($VideoPerfLogging) { '/p:VideoPerfLogging=true' } else { '/p:VideoPerfLogging=false' }

foreach ($tool in @($MSBuild, $clang, $ar)) {
    if (-not (Test-Path $tool)) { throw "Required build tool not found: $tool" }
}

$null = New-Item -ItemType Directory -Force $runtime, $helperObjects, $output
$kernelObject = Join-Path $runtime 'kernel_import.o'
$kernelArchive = Join-Path $runtime 'kernel_import.a'
Copy-Item (Join-Path $rxdkLib 'libc.a'), (Join-Path $rxdkLib 'libcpp.a') $runtime -Force
& $clang --target=powerpc64-unknown-xbox360 -c (Join-Path $rxdkLib 'kernel_import.s') -o $kernelObject
if ($LASTEXITCODE -ne 0) { throw 'Could not compile RXDK kernel imports for Clang.' }
if (Test-Path $kernelArchive) { Remove-Item $kernelArchive -Force }
& $ar rcs $kernelArchive $kernelObject
if ($LASTEXITCODE -ne 0) { throw 'Could not create the RXDK Clang kernel-import archive.' }

$helperMembers = @('crtfpr.o', 'crtgpr.o', 'crtvmx.o', 'chkstk.o', 'u64tod.o')
& $ar x "--output=$helperObjects" (Join-Path $rxdkLib 'libcMT.a') @helperMembers
if ($LASTEXITCODE -ne 0) { throw 'Could not extract RXDK Clang ABI helper objects.' }
if (Test-Path $helperLib) { Remove-Item $helperLib -Force }
$objects = $helperMembers | ForEach-Object { Join-Path $helperObjects $_ }
& $ar rcs $helperLib @objects
if ($LASTEXITCODE -ne 0) { throw 'Could not create RXDK Clang ABI helper archive.' }

function New-DiscArchive($Name, $ObjectDir, $Members) {
    $archive = Join-Path $output $Name
    $objects = @($Members | ForEach-Object { Join-Path $ObjectDir "src_$_.o" })
    if (Test-Path $archive) { Remove-Item -LiteralPath $archive }
    & $ar rcs $archive @objects
    if ($LASTEXITCODE -ne 0) { throw "Could not create $archive." }
    Write-Host "Built: $archive"
}

if ($CdExtractOnly) {
    $objectDir = Join-Path $PSScriptRoot "build\obj\$Configuration-cd-extract"
    $properties = @("/p:Configuration=$Configuration", '/p:Platform=Xbox 360',
        "/p:RxdkClangRoot=$clangRoot", "/p:RxdkInstallDir=$RxdkRoot",
        "/p:RxdkLibcDir=$runtime", "/p:RxdkHelperLib=$helperLib", "/p:OutDir=$output\")
    & $MSBuild $project /m:1 /t:ClCompile /nologo /v:minimal @properties @ffmpegProperties `
        '/p:CdExtractOnly=true' "/p:IntDir=$objectDir\"
    if ($LASTEXITCODE -ne 0) { throw 'Could not compile the standalone CD extractor.' }
    New-DiscArchive 'lib360disc-drive.a' $objectDir @('XboxOpticalDrive', 'Disc360Drive')
    New-DiscArchive 'lib360disc-xam.a' $objectDir @('Disc360Xam')
    New-DiscArchive 'lib360disc-cd-extract.a' $objectDir @('CdRip', 'Disc360CdExtract', 'CdDiscId', 'CdDiagnostics', 'FfmpegThreadPlatform')
    & $MSBuild (Join-Path $PSScriptRoot 'disc-info.vcxproj') /m:1 /t:Rebuild /nologo /v:minimal `
        @properties @ffmpegProperties '/p:CdExtractExample=true' `
        "/p:DriveLibrary=$output\lib360disc-drive.a" "/p:ExtractLibrary=$output\lib360disc-cd-extract.a" `
        "/p:XamLibrary=$output\lib360disc-xam.a" `
        "/p:IntDir=$PSScriptRoot\build\obj\$Configuration-cd-extract-smoke\"
    if ($LASTEXITCODE -ne 0) { throw 'Could not link the standalone CD extraction example.' }
    return
}

$null = New-Item -ItemType Directory -Force $dvdObjects

# RXDK's XDK-header mode is required by the renderer, but is not suitable for
# compiling upstream C sources. Compile those as pure RXDK C, then archive them.
& $MSBuild $libraryProject /t:Clean /nologo /v:minimal `
    '/p:Configuration=Release' '/p:Platform=Xbox 360' `
    "/p:RxdkClangRoot=$clangRoot" "/p:RxdkInstallDir=$RxdkRoot" `
    "/p:RxdkLibcDir=$runtime" "/p:IntDir=$dvdObjects\" "/p:DvdDeviceSource=$deviceSource"
if ($LASTEXITCODE -ne 0) { throw 'Could not clean RXDK DVD library objects.' }

# RXDK off_t is 32-bit. Widen only the byte offset passed to the stream
# callback; do not alter libc seek types or the pinned upstream checkout.
$deviceText = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'deps\libdvdcss\src\device.c'))
$oldSeek = 'off_t i_seek = (off_t) i_blocks * (off_t) DVDCSS_BLOCK_SIZE;'
$newSeek = 'uint64_t i_seek = (uint64_t) i_blocks * DVDCSS_BLOCK_SIZE;'
if ([regex]::Matches($deviceText, [regex]::Escape($oldSeek)).Count -ne 1) {
    throw 'Recheck the libdvdcss stream seek adaptation against the pinned source.'
}
$oldStreamIoctls = "int dvdcss_use_ioctls( dvdcss_t dvdcss )`n{`n    if( dvdcss->p_stream )`n        return 0;"
$newStreamIoctls = @'
extern int dvd360_css_stream_fd(void *, const dvdcss_stream_cb *);

int dvdcss_use_ioctls( dvdcss_t dvdcss )
{
    if( dvdcss->p_stream )
    {
        dvdcss->i_fd = dvd360_css_stream_fd(dvdcss->p_stream, dvdcss->p_stream_cb);
        return dvdcss->i_fd != -1;
    }
'@
$deviceText = $deviceText.Replace("`r`n", "`n")
if ([regex]::Matches($deviceText, [regex]::Escape($oldStreamIoctls)).Count -ne 1) {
    throw 'Recheck the libdvdcss stream ioctl adaptation against the pinned source.'
}
$null = New-Item -ItemType Directory -Force (Split-Path $deviceSource)
[IO.File]::WriteAllText($deviceSource,
    $deviceText.Replace($oldSeek, $newSeek).Replace($oldStreamIoctls, $newStreamIoctls))

& $MSBuild $libraryProject /t:ClCompile /nologo /v:minimal `
    '/p:Configuration=Release' '/p:Platform=Xbox 360' `
    "/p:RxdkClangDebug=$dvdDebug" "/p:DvdDiagnosticBuild=$dvdDebug" `
    "/p:RxdkClangRoot=$clangRoot" "/p:RxdkInstallDir=$RxdkRoot" `
    "/p:RxdkLibcDir=$runtime" "/p:IntDir=$dvdObjects\" "/p:DvdDeviceSource=$deviceSource"
if ($LASTEXITCODE -ne 0) { throw 'Compiling the DVD libraries with RXDK Clang failed.' }
$libraryObjects = @(Get-ChildItem $dvdObjects -Filter '*.o' | ForEach-Object FullName)
if ($libraryObjects.Count -eq 0) { throw 'RXDK Clang produced no DVD library objects.' }
if (Test-Path $dvdLibrary) { Remove-Item $dvdLibrary -Force }
& $ar rcs $dvdLibrary @libraryObjects
if ($LASTEXITCODE -ne 0) { throw 'Could not archive the DVD library objects.' }

if ($DiscInfo) {
    $discProject = Join-Path $PSScriptRoot 'disc-info.vcxproj'
    $driveArchive = Join-Path $output 'lib360disc-drive.a'
    $cddaArchive = Join-Path $output 'lib360disc-cdda.a'
    $xamArchive = Join-Path $output 'lib360disc-xam.a'
    $dvdInfoArchive = Join-Path $output 'lib360disc-dvd-info.a'
    $driveObjects = Join-Path $PSScriptRoot "build\obj\$Configuration-drive"
    $exampleObjects = Join-Path $PSScriptRoot "build\obj\$Configuration-disc-info"
    $properties = @("/p:Configuration=$Configuration", '/p:Platform=Xbox 360',
        "/p:RxdkClangRoot=$clangRoot", "/p:RxdkInstallDir=$RxdkRoot",
        "/p:RxdkLibcDir=$runtime", "/p:RxdkHelperLib=$helperLib", "/p:OutDir=$output\")
    & $MSBuild $discProject /m:1 /t:ClCompile /nologo /v:minimal @properties `
        '/p:DriveArchiveOnly=true' "/p:IntDir=$driveObjects\"
    if ($LASTEXITCODE -ne 0) { throw 'Could not compile the optical drive library.' }
    $objects = 'src_XboxOpticalDrive.o', 'src_Disc360Drive.o' | ForEach-Object { Join-Path $driveObjects $_ }
    if (Test-Path $driveArchive) { Remove-Item $driveArchive -Force }
    & $ar rcs $driveArchive @objects
    if ($LASTEXITCODE -ne 0) { throw 'Could not archive the optical drive library.' }
    if (Test-Path $cddaArchive) { Remove-Item $cddaArchive -Force }
    $objects = 'Disc360Cdda', 'Disc360CddaNative', 'DvdXAudioOutput' |
        ForEach-Object { Join-Path $driveObjects "src_$_.o" }
    & $ar rcs $cddaArchive @objects
    if ($LASTEXITCODE -ne 0) { throw 'Could not archive the CD playback library.' }
    if (Test-Path $xamArchive) { Remove-Item $xamArchive -Force }
    & $ar rcs $xamArchive (Join-Path $driveObjects 'src_Disc360Xam.o')
    if ($LASTEXITCODE -ne 0) { throw 'Could not archive the XAM compatibility library.' }
    $objects = 'src_Disc360DvdInfo.o', 'src_XboxDvdStream.o' | ForEach-Object { Join-Path $driveObjects $_ }
    if (Test-Path $dvdInfoArchive) { Remove-Item $dvdInfoArchive -Force }
    & $ar rcs $dvdInfoArchive @objects
    if ($LASTEXITCODE -ne 0) { throw 'Could not archive the DVD information library.' }
    New-DiscArchive 'lib360disc-dvd-nav.a' $driveObjects @('DvdNavInput', 'XboxDvdStream')
    & $MSBuild $discProject /m:1 /t:Rebuild /nologo /v:minimal @properties `
        "/p:DriveLibrary=$driveArchive" "/p:XamLibrary=$xamArchive" `
        "/p:DvdInfoLibrary=$dvdInfoArchive" "/p:DvdLibraries=$dvdLibrary" "/p:IntDir=$exampleObjects\"
    if ($LASTEXITCODE -ne 0) { throw 'Could not build disc-info.' }
    Write-Host "Built: $driveArchive"
    Write-Host "Built: $cddaArchive"
    Write-Host "Built: $xamArchive"
    Write-Host "Built: $dvdInfoArchive"
    Write-Host "Built: $(Join-Path $output 'disc-info.xex')"
    return
}

$bearSslProperties = @('/p:Configuration=Release', '/p:Platform=Xbox 360',
    "/p:RxdkClangRoot=$clangRoot", "/p:RxdkInstallDir=$RxdkRoot", "/p:RxdkLibcDir=$runtime",
    "/p:BearSslRoot=$BearSslRoot", "/p:IntDir=$bearSslObjects\")
& $MSBuild $libraryProject /t:Clean /nologo /v:minimal @bearSslProperties
if ($LASTEXITCODE -ne 0) { throw 'Could not clean BearSSL objects.' }
& $MSBuild $libraryProject /t:ClCompile /nologo /v:minimal @bearSslProperties
if ($LASTEXITCODE -ne 0) { throw 'Compiling BearSSL with RXDK Clang failed.' }
$objects = @(Get-ChildItem $bearSslObjects -Filter '*.o' | ForEach-Object FullName)
if ($objects.Count -eq 0) { throw 'RXDK Clang produced no BearSSL objects.' }
if (Test-Path $bearSslLibrary) { Remove-Item $bearSslLibrary -Force }
& $ar rcs $bearSslLibrary @objects
if ($LASTEXITCODE -ne 0) { throw 'Could not archive the BearSSL objects.' }

$variant = if ($PlaybackLibrary) { "$Configuration-playback" } else { $Configuration }
$resourceDir = Join-Path $PSScriptRoot "build\embedded\$variant"
$objectDir = Join-Path $PSScriptRoot "build\obj\$variant"
& (Join-Path $PSScriptRoot 'tools\embed-resources.ps1') -Directory $resourceDir `
    -Assets (Join-Path $PSScriptRoot 'assets') -RxdkRoot $RxdkRoot -PlaybackLibrary:$PlaybackLibrary

& $MSBuild $project /m:1 /t:ClCompile /nologo /v:minimal `
    "/p:Configuration=$Configuration" '/p:Platform=Xbox 360' `
    "/p:RxdkClangRoot=$clangRoot" "/p:RxdkInstallDir=$RxdkRoot" `
    "/p:RxdkLibcDir=$runtime" "/p:RxdkHelperLib=$helperLib" `
    "/p:DvdLibraries=$dvdLibrary" `
    "/p:BearSslRoot=$BearSslRoot" `
    "/p:BearSslLibrary=$bearSslLibrary" `
    "/p:EmbeddedResourceDir=$resourceDir" `
    $videoPerfProperty `
    @ffmpegProperties `
    "/p:PlaybackLibrary=$($PlaybackLibrary.IsPresent)" `
    "/p:OutDir=$output\" "/p:IntDir=$objectDir\"
if ($LASTEXITCODE -ne 0) {
    throw "SDK build failed with exit code $LASTEXITCODE"
}
if ($PlaybackLibrary) {
    New-DiscArchive 'lib360disc-cd-extract.a' $objectDir @('CdRip', 'Disc360CdExtract', 'CdDiscId', 'CdDiagnostics', 'FfmpegThreadPlatform')
    New-DiscArchive 'lib360disc-cd-lookup.a' $objectDir @('CdLookup', 'Disc360CdLookup', 'CdDiscId', 'CdDiagnostics')
    New-DiscArchive 'lib360disc-dvd-nav.a' $objectDir @('DvdNavInput', 'XboxDvdStream')
    New-DiscArchive 'lib360disc-dvd-decode.a' $objectDir @('Disc360DvdSession', 'DvdFrameProbe', 'FfmpegFileIo', 'FfmpegAudio', 'FfmpegThreadPlatform')
    New-DiscArchive 'lib360disc-d3d9.a' $objectDir @('DvdD3dOutput')
    New-DiscArchive 'lib360disc-xaudio2.a' $objectDir @('DvdXAudioOutput')
    New-DiscArchive 'lib360disc-dvd-native.a' $objectDir @('Disc360DvdNative')
    New-DiscArchive 'lib360disc-xui-osd.a' $objectDir @('Disc360DvdOsd', 'DvdFrameOsd', 'PlaybackOsd', 'DvdEmbeddedResources')
    $archive = Join-Path $output 'libdvd360playback.a'
    $objects = @(Get-ChildItem -LiteralPath $objectDir -Filter '*.o' -File | ForEach-Object FullName)
    if ($objects.Count -eq 0) { throw 'RXDK Clang produced no playback library objects.' }
    if (Test-Path -LiteralPath $archive) { Remove-Item -LiteralPath $archive -Force }
    & $ar rcs $archive @objects
    if ($LASTEXITCODE -ne 0) { throw 'Could not archive the playback library objects.' }
    Write-Host "Built: $archive"
    if ($CdPlaybackExample) {
        & $MSBuild (Join-Path $PSScriptRoot 'disc-info.vcxproj') /m:1 /t:Rebuild /nologo /v:minimal `
            "/p:Configuration=$Configuration" '/p:Platform=Xbox 360' '/p:CdPlaybackExample=true' `
            "/p:RxdkClangRoot=$clangRoot" "/p:RxdkInstallDir=$RxdkRoot" `
            "/p:RxdkLibcDir=$runtime" "/p:RxdkHelperLib=$helperLib" `
            "/p:CddaLibrary=$output\lib360disc-cdda.a" "/p:DriveLibrary=$output\lib360disc-drive.a" `
            "/p:XamLibrary=$output\lib360disc-xam.a" `
            "/p:ExtractLibrary=$output\lib360disc-cd-extract.a" `
            "/p:LookupLibrary=$output\lib360disc-cd-lookup.a" `
            "/p:OsdLibrary=$output\lib360disc-xui-osd.a" `
            "/p:BearSslLibrary=$bearSslLibrary" @ffmpegProperties "/p:OutDir=$output\" `
            "/p:IntDir=$PSScriptRoot\build\obj\$Configuration-cd-playback-smoke\"
        if ($LASTEXITCODE -ne 0) { throw 'Could not build the CD playback example.' }
        Write-Host "Built: $(Join-Path $output 'cd-playback-smoke.xex')"
        & $MSBuild (Join-Path $PSScriptRoot 'disc-info.vcxproj') /m:1 /t:Rebuild /nologo /v:minimal `
            "/p:Configuration=$Configuration" '/p:Platform=Xbox 360' '/p:CdLookupExample=true' `
            "/p:RxdkClangRoot=$clangRoot" "/p:RxdkInstallDir=$RxdkRoot" `
            "/p:RxdkLibcDir=$runtime" "/p:RxdkHelperLib=$helperLib" `
            "/p:DriveLibrary=$output\lib360disc-drive.a" "/p:LookupLibrary=$output\lib360disc-cd-lookup.a" `
            "/p:BearSslLibrary=$bearSslLibrary" @ffmpegProperties "/p:OutDir=$output\" `
            "/p:IntDir=$PSScriptRoot\build\obj\$Configuration-cd-lookup-smoke\"
        if ($LASTEXITCODE -ne 0) { throw 'Could not build the CD lookup example.' }
    }
    if ($DvdExamples) {
        foreach ($example in 'DvdNav', 'DvdDecode', 'DvdSession') {
            & $MSBuild (Join-Path $PSScriptRoot 'disc-info.vcxproj') /m:1 /t:Rebuild /nologo /v:minimal `
                "/p:Configuration=$Configuration" '/p:Platform=Xbox 360' "/p:${example}Example=true" `
                "/p:RxdkClangRoot=$clangRoot" "/p:RxdkInstallDir=$RxdkRoot" `
                "/p:RxdkLibcDir=$runtime" "/p:RxdkHelperLib=$helperLib" `
                "/p:DriveLibrary=$output\lib360disc-drive.a" "/p:DvdLibraries=$dvdLibrary" `
                "/p:NavLibrary=$output\lib360disc-dvd-nav.a" "/p:DecodeLibrary=$output\lib360disc-dvd-decode.a" `
                "/p:NativeLibrary=$output\lib360disc-dvd-native.a" "/p:D3dLibrary=$output\lib360disc-d3d9.a" `
                "/p:AudioLibrary=$output\lib360disc-xaudio2.a" "/p:OsdLibrary=$output\lib360disc-xui-osd.a" `
                "/p:XamLibrary=$output\lib360disc-xam.a" `
                @ffmpegProperties "/p:OutDir=$output\" `
                "/p:IntDir=$PSScriptRoot\build\obj\$Configuration-$example-smoke\"
            if ($LASTEXITCODE -ne 0) { throw "Could not link the $example example." }
        }
    }
    if ($PackageSdk) {
        $sdk = Join-Path $PSScriptRoot "build\sdk\$Configuration"
        $include = New-Item -ItemType Directory -Force (Join-Path $sdk 'include')
        $lib = New-Item -ItemType Directory -Force (Join-Path $sdk 'lib')
        $examples = New-Item -ItemType Directory -Force (Join-Path $sdk 'examples')
        Copy-Item (Join-Path $PSScriptRoot 'include\lib360disc') $include.FullName -Recurse -Force
        $modules = 'drive', 'cdda', 'xam', 'dvd-info', 'cd-extract', 'cd-lookup',
                   'dvd-nav', 'dvd-decode', 'd3d9', 'xaudio2', 'dvd-native'
        foreach ($module in $modules) {
            Copy-Item (Join-Path $output "lib360disc-$module.a") $lib.FullName -Force
        }
        Copy-Item (Join-Path $PSScriptRoot 'examples\*.cpp') $examples.FullName -Force
        Copy-Item (Join-Path $PSScriptRoot 'docs\SDK.md'), (Join-Path $PSScriptRoot 'LICENSE') $sdk -Force
        Write-Host "Staged SDK: $sdk"
    }
    return
}
