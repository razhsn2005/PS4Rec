# PS4Rec native encoder findings

## Target and evidence

The target is a 500 GB PS4 Slim CUH-2016A running system software 13.52 and GoldHEN v2.4b18.10. No matching firmware manifest, typed 13.52 encoder headers or on-console execution environment was available. All export matches below refer to the installed reference files. The bundled shadPS4 reports 14.040.001 through the guest API. It cannot establish 13.52 compatibility.

The local OpenOrbis SDK, supplied [reference snapshots](../references/), and the ELF module set under `D:\Software\shadPS4\sys_modules` were examined. The module set has no confirmed association with a particular target console. Its `libSceSysmodule.sprx` (SHA-256 `e64d8bc67f47cb756f3706ab0803b228aff7108d733b704720c6e2e55ee6b61f`) pairs the names below with these IDs. A module-table entry establishes a mapping only. Game-process availability and permissions require a runtime test.

| Module | ID | Evidence |
|---|---|---|
| M4aacEnc | public 0x00BC | Present, AJM-backed, seven named exports |
| VencCore | internal 0x80000016 | Table entry only. OpenOrbis also flags the missing file |
| VideoRecording | public 0x0085 | Recorder session controls and pixel conversion |
| Avcap | internal 0x80000003 | VSH capture and read interface |

The public loader takes an OrbisSysModule. Internal IDs use a distinct internal API. PS4Rec avoids speculative internal loads. The installed headers list most codec functions as untyped placeholders. [OpenOrbis IDs](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/blob/master/include/orbis/_types/sysmodule.h) · [Loader declarations](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/blob/master/include/orbis/Sysmodule.h) · [Library inventory](https://www.psdevwiki.com/ps4/Libraries)

## AAC

The local `libSceM4aacEnc.sprx` SHA-256 is `615ef5de3f6e790b4b9aeda6f905f275897e0de6fb6b32655586abf44625430e`. Its dynamic fingerprint starts with `ec1e8ea87b4464d0f61424360fe5c753`. The ELF contains a build path with identifier J02690760. That identifier does not establish a firmware version. Matching symbols against the ELF dynamic export table yielded these NIDs.

| sceM4aacEnc suffix | NID |
|---|---|
| CreateEncoder | U2iepfgrDMg |
| Encode | Fqn-wkJCOes |
| Flush | +MdgHI0TYOw |
| DeleteEncoder | z394AzuRItE |
| ClearContext | uPqxvaoLkbM |
| EncodeWithPriority | GXQ2KV8thlc |
| FlushWithPriority | 1LChgwRxJs0 |

Observed x86-64 calls in this build use integer arguments and pointers. Create checks 1–2 channels, 48,000 Hz, a minimum of 28,000 bit/s and maximum of 160,000 bit/s times the channel count, a 0/1 format selector, a mode word and a required error output. It returns an AJM instance or a negative code. The wrapper builds its own 24-byte AJM control block. The zero format selector maps to S16. Encode takes instance, input, byte count (at most 8,192), output, output-length pointer and error pointer. Flush omits input and input length. Both set a 1,536-byte output capacity and synchronously wait for AJM. Delete takes instance and error pointer. [AJM types](https://github.com/shadps4-emu/shadPS4/blob/main/src/core/libraries/ajm/ajm.h)

These are observations for one binary. The mapping of mode bits to transport, actual accepted bitrates, encoder priming, flush behavior and availability of AJM codec 5 require runtime checks. The [FDK manual](../references/aacEncoder.pdf) describes a different encoder. Its delay values cannot establish Sony's delay.

## AVC blockers

The emulator symbol catalogue contains VencCore query, sequence, frame, encode and access-unit retrieval names. No corresponding PS4 implementations or typed declarations were located. Candidate NIDs computed from names include `RF1wYlwx+e8` (VencCoreCreateEncoder), `Fuy39y9QJdE` (VencCoreSyncEncode) and `tOEgO3XNm+o` (VencCoreGetAuData). These remain unverified against actual exports. VCE requires verified surface ownership, pixel layout, fences, SPS/PPS retrieval, timestamps, rate control, IDR and drain semantics.

VideoRecording exports Open/Open2, Start, Stop, Close and CopyBGRAtoNV12. Its available interface lacks a verified compressed access-unit callback. Avcap exports sceVshAvcapOpenVideo (`G-w5-0Oy+Pc`) and sceVshAvcapReadVideo (`Axq72jlliZk`). An independent project reports 720p capture on specific firmware with system modifications. This does not establish 1080p frame submission from PS4Rec's ring, permission for the daemon, or control of bitrate and IDR. No supported native device interface for those operations was identified in the installed SDK. [PS4 capture evidence](https://github.com/seregonwar/PBS-Payload)

The supplied Linux report describes CQP-only VCE at up to 1080p with Baseline, Main and High profiles on Slim, Pro and later Fat systems. Its launch Aeolia exception concerns firmware loading by that Linux driver. Native Sony availability is unknown for each revision. Desktop AMF suggests asynchronous submission and completion, but supplies no Orbis surface or synchronization ABI. [Linux driver report](https://dionkill.github.io/ps4-linux-tutorial/postinstall.html) · [AMF reference](<../references/AMD Advanced Media Framework documentation.mhtml>)

## Container and distribution

RFC 9559 defines TrackEntry, CodecDelay, DiscardPadding and block timing. The Matroska codec registry specifies A_PCM/INT/LIT for signed little-endian PCM and A_AAC with AudioSpecificConfig and one raw AAC access unit per block. [RFC 9559](../references/rfc9559.pdf) · [Codec mappings](https://www.matroska.org/technical/codec_specs.html)

The build uses local firmware services and redistributes no Sony encoder modules. The supplied references establish no grant to redistribute firmware or license third-party codecs. Distribution rights remain unverified.
