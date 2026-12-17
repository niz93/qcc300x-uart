# qcc300x-uart

Bidirectional raw UART extension for the Qualcomm QCC300x Sink Application, originating from CDCEMU2000. Current development target: **QCC3003**; source portability to other QCC300x variants is not yet validated. This is a software prototype, not a verified flashable release.

## What is included

- UART/3 VM application source: playback, AVRCP status/time/metadata, tagged passthrough acknowledgements, multi-device control, pairing/device management, volume/mute, HFP and browsing.
- Version-locked integration recipe for ADK QCC300x 1.0.167 / BlueLab 7.1. The recipe contains original additions and minimal edits; modified vendor lines are reconstructed locally from the separately obtained SDK instead of being copied into the recipe.
- Windows Tkinter COM-port test GUI and protocol reference.
- Build helper and patch integrity checks.

**Not included:** Qualcomm ADK, BlueLab, vendor libraries and firmware, XUV images, imported CDCEMU2000 configuration or device dumps. Obtain the SDK through a source you are authorized to use and comply with its license and any applicable confidentiality terms. Obtain device-specific configuration separately. No license for the repository's original code has been selected yet.

## Windows tester

Install Python 3.12 with Tkinter. Run the following in PowerShell:

    cd gui
    .\install.cmd
    .\run-gui.cmd

The GUI uses pyserial 3.5, installed into the local vendor directory. No system Tcl environment is changed. Parser test:

    python gui/qcc_uart_gui.py --selftest

UART: 38400 baud, 8N1, no RTS/CTS. Use the correct I/O voltage and pin mapping for the module; configuration is hardware-specific. See [protocol reference](docs/UART-PROTOCOL.md).

## Build

Prerequisites: separately obtained ADK QCC300x 1.0.167, BlueLab 7.1, required SDK libraries already built/available, Python 2.7 (SDK tooling) and Python 3 (patch tool). Use a separate working copy of the SDK. The QCC3003 build used the SW01 configuration imported from CDCEMU2000; import and verify your own device's configuration independently before building. The template is not a substitute for checking PIOs and hardware resources.

    python tools/apply_uart.py --adk-app "C:\path\to\adk\app" --check
    python tools/apply_uart.py --adk-app "C:\path\to\adk\app" --apply

The tool checks SHA-256 of every normalized input and result, refuses mismatched releases and backs up the replaced SDK files alongside the originals. CRLF/LF differences are normalized. The source compatibility recipe is deliberately pinned to this ADK version.

    .\build.ps1 -AdkApp "C:\path\to\adk\app" -BlueLabApp "C:\path\to\bluelab\app" -Python27Dir "C:\path\to\python27"

The helper builds **QCC3003** only. The ADK provides QCC3001/3002 BGA/CSP, QCC3004 and QCC3005 target configurations, but these still require transport, feature, flash-layout and pin validation before they can be supported. Other chips must not be flashed with the QCC3003 result.

The raw UART transport replaces USB application transport; USB audio is disabled, AHI is configured for SPI, and existing USB DFU boot-mode settings are retained. The VM .app build is not an assembled production flash image.

## Validation

- QCC3003 VM compile/link: passed (UART/3).
- Windows GUI parser synthetic test and GUI startup smoke test: passed.
- Patch recipe: verified against the preserved pre-UART ADK source files and compared byte-for-byte after newline normalization with the built UART/3 files.
- Physical device, UART electrical interface, actual AVRCP confirmations, HFP, browsing and firmware image packaging: **not yet tested**.
