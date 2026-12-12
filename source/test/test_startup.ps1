$ErrorActionPreference = 'Stop'
Push-Location "$PSScriptRoot\..\.."
try {
    $objects = @(Get-ChildItem build/release/CMakeFiles/lhdc_streamer.dir/src -Filter '*.obj' |
        Where-Object Name -NotIn 'main.c.obj','lhdc_streamer.c.obj','tray.c.obj' |
        Select-Object -ExpandProperty FullName)
    gcc -std=gnu99 -O0 -Isource/src -Isource/third_party/btstack/src `
        -Isource/third_party/btstack/platform/windows -Isource/third_party/btstack/chipset/realtek `
        -Isource/third_party/lhdcv5-encoder/include source/test/test_startup.c @objects `
        build/release/libbtstack.a build/release/liblhdcv5_enc.a -lsetupapi -lwinusb -lole32 -lwinmm `
        -ladvapi32 -lshell32 -luser32 -lgdi32 -lmsimg32 -lurlmon -lwininet -lwinhttp -o build/test_startup.exe
    if ($LASTEXITCODE) { throw 'Startup test build failed' }
    & .\build\test_startup.exe
    if ($LASTEXITCODE) { throw 'Startup test failed' }
} finally {
    Pop-Location
}
