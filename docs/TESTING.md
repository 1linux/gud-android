# Bauen und Testen

## App

JDK 11 und Android SDK (Plattform 28, Build-Tools 33.0.0, NDK 25.1.8937393,
CMake 3.22.1) nötig, `JAVA_HOME` und `ANDROID_HOME` setzen:

    cd android
    ./gradlew assembleDebug lintDebug

Die App liegt danach in `android/app/build/outputs/apk/debug/app-debug.apk`.

## PC-Werkzeuge (Ubuntu)

    sudo apt install cmake ninja-build g++ pkg-config libusb-1.0-0-dev liblz4-dev adb
    cmake -S host -B build/host -G Ninja
    cmake --build build/host

Tests ohne Gerät, auch mit nachgestelltem Gerät über TCP:

    ctest --test-dir build/host

## Protokollbibliothek

    cmake -S protocol -B build/protocol -G Ninja
    cmake --build build/protocol && ctest --test-dir build/protocol

Mit AddressSanitizer, UBSan und Fuzzer (Clang, `libclang-rt-dev`):

    cmake -S protocol -B build/fuzz -G Ninja -DGUD_FUZZ=ON \
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
    cmake --build build/fuzz && ctest --test-dir build/fuzz
    mkdir -p corpus && build/fuzz/parser_fuzz -max_total_time=600 corpus

Windows: `cmake -S protocol -B build/p-msvc -G "Visual Studio 17 2022"`, dann mit
`--config Release` bauen und mit `ctest -C Release` testen.

`protocol/gud.h` ist die unveränderte Kopie von `include/drm/gud.h` aus drm-misc-next
(Commit 5eb3613c6c87). Portabel wird sie über `protocol/gud.hpp` eingebunden.

## Mit einem Gerät

Nötig sind USB-Debugging und der Debug-Build der App. Nur er meldet die Prüfsumme seines
Bildspeichers und öffnet den TCP-Port:

    adb install -r app-debug.apk
    adb shell am start -n de.gudaoa.display/.MainActivity

    # über TCP
    adb forward tcp:27750 tcp:27750
    build/host/gud-aoa-send --tcp 27750 --test --bench 5

    # über AOA, VID:PID und Seriennummer stehen in "lsusb -v"
    sudo build/host/gud-aoa-switch VID:PID --serial SERIENNUMMER --probe
    sudo build/host/gud-aoa-switch VID:PID --serial SERIENNUMMER
    sudo build/host/gud-aoa-send --serial SERIENNUMMER --test --bench 5

`gud-aoa-switch` verlangt immer VID:PID und sucht nicht selbst nach Geräten. Die USB-ID
eines Handys kann je nach USB-Einstellung wechseln. Das Umschalten endet mit dem Abstecken
des Kabels.

Exit-Code 0 bedeutet: alle Prüfsummen gleich. `--watch SEKUNDEN` zeigt das Testbild und
folgt Drehungen, Strg+C beendet es. Rot gehört nach links oben, Grün nach rechts oben,
Blau nach links unten, Weiß nach rechts unten. `GUD_TRACE=1` gibt die Größe jeder
Bildübertragung aus.
