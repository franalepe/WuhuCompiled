<p align="center">
  <img src="assets/banner.png" alt="WuhuCompiled Banner" width="100%">
</p>

<h1 align="center">WuhuCompiled</h1>

<p align="center">
  <strong>Port nativo a PC (Windows x64 / Vulkan) por recompilación estática de <em>Wii Sports</em>, <em>Wii Sports Resort</em> y el Disco 2-en-1</strong>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-009AC7?style=for-the-badge" alt="Platform">
  <img src="https://img.shields.io/badge/Renderer-Vulkan-E11D48?style=for-the-badge" alt="Vulkan">
  <img src="https://img.shields.io/badge/Framerate-60%20Hz%20Clock%20%2B%20%3E60%20FPS%20GPU%20Interpolation-16A34A?style=for-the-badge" alt="FPS">
  <img src="https://img.shields.io/badge/License-GPL--3.0-slate?style=for-the-badge" alt="License">
</p>

---

> [!IMPORTANT]
> **Aviso Legal (Bring Your Own Disc):** Este repositorio y sus lanzamientos **NO contienen ROMs, ISOs, `.rvz`, binarios propietarios ni assets con copyright de Nintendo**. Debes aportar tu propia copia legal en formato `.rvz`, `.iso` o `.wbfs`; el lanzador extrae y prepara automáticamente los tres títulos desde tu disco en el primer arranque.

---

## ¿Qué es WuhuCompiled?

**WuhuCompiled** recompila de forma estática el código PowerPC original de **Wii Sports (`RSPE01`)**, **Wii Sports Resort (`RZTE01`)** y del **Selector Oficial 2-en-1 (`SP2E01`)** a código máquina nativo `x86_64` mediante **DolRecomp + GXRuntime**, ejecutándose sobre un chasis adaptado de **ModernGekko / Dolphin (Vulkan)**.

Además del salto de compilación estática a nativo, WuhuCompiled incorpora una interfaz inspirada en el Menú Wii original, audio `.brstm` nativo sin latencia, menú de control en vivo dentro del juego (`ESC` / `F2`) y un motor de interpolación gráfica para aprovechar monitores modernos de **90, 120, 144, 240+ Hz**.

<p align="center">
  <img src="assets/launcher_preview.png" alt="WuhuCompiled Launcher Preview" width="88%">
</p>

---

## Arquitectura de Alto Rendimiento e Interpolación >60 FPS

### 1. Reloj Determinista de 60 Hz + Interpolación de Sub-Frames en Vulkan
Los títulos de Wii *Sports* y *Sports Resort* tienen sus físicas (trayectorias de pelota, efecto Magnus en Ping-Pong/Tenis, colisiones y temporizadores) atadas estrictamente a **60 fotogramas lógicos por segundo (`60 VPS = 100%`)**. Subir el reloj interno rompería la física o aceleraría la partida.

WuhuCompiled separa la simulación del refresco visual:
- **Simulación determinista a `60 Hz` exactos (`100%`)**: física, entrada de mando, audio e IA corren exactamente al ritmo original sin aceleraciones.
- **Síntesis de sub-frames en GPU (`FrameInterpolator` + `Present.cpp`)**: la GPU Vulkan interpola cámaras, matrices de proyección y movimiento entre fotogramas lógicos (`Auto`, `90`, `120`, `144` o `Ilimitado`), entregando fluidez real en monitores de alta tasa de refresco y pantallas grandes manteniendo el juego a velocidad `1:1`.

### 2. Ventajas frente a la emulación tradicional
| Aspecto | Emulación Tradicional | WuhuCompiled (Recompilación Estática) |
| :--- | :--- | :--- |
| **Traducción CPU PowerPC → x86_64** | JIT dinámico en tiempo real | **Compilación AOT estática (`-O3`)** a DLLs nativas |
| **FPU y Paired-Singles** | Emulación por bloques en runtime | **Inline SSE2/AVX + fast-path IEEE** sin stalls |
| **Lecturas EFB (`GXPeekZ` en Resort)** | Bloqueos síncronos CPU↔GPU (`vkWaitForFences`) | **Caché sombra EFB lock-free en RAM** (~2 ns sin bajar el % de velocidad) |
| **Configuración en partida** | Requiere pausar/salir al frontend externo | **Centro de Control In-Game (`ESC` / `F2`)** sin reiniciar |

---

## Características Principales

- **Centro de Control In-Game (`ESC` o `F2`)**:
  - Cambia **Resolución interna**, **Modo de FPS / Interpolación**, **VSync**, **MSAA/SSAA** y **Filtro Anisotrópico** en caliente.
  - **Soporte nativo para [PepoMote](https://github.com/PepoTechYT/PepoMote) y Wiimotes reales por Bluetooth (1–4 jugadores)**: abre o recarga la configuración del mando **sin cerrar el juego**.
  - **Savestates rápidos** (`Guardar` / `Cargar`), **NetPlay P2P** (Crear o Unirse a sala) y cambio directo entre canales.
- **Lanzador Estilo Menú Wii (`WuhuCompiled.exe`)**:
  - Reproducción nativa de las pistas `.brstm` extraídas de tu disco (Menú Wii, Isla Wuhu, Wii Sports y Wii Sports Resort) vía Win32 `waveOut` (`M` para silenciar).
  - **Extractor 3-en-1 autónomo**: con un solo volcado del disco 2-en-1 (`SP2E01`), sintetiza automáticamente las estructuras independientes de *Wii Sports* y *Wii Sports Resort* mediante hardlinks NTFS sin duplicar gigabytes en disco.

### Juega con tu Teléfono como un Mando de Wii Real ([PepoMote](https://github.com/PepoTechYT/PepoMote))
¿No tienes un Wii Remote físico ni barra sensora? **WuhuCompiled** viene preconfigurado para integrarse por red local (**DSU `127.0.0.1:26760`**) con **[PepoMote](https://github.com/PepoTechYT/PepoMote)**, la herramienta de código abierto creada por **PepoTech**:
- **Tu móvil (Android / iOS) se convierte en un Wiimote + MotionPlus completo**: usa el giroscopio y acelerómetro del teléfono para golpear la pelota en Ping-Pong, sacar en Tenis o manejar la espada en Esgrima.
- **Incluye puntero infrarrojo (IR) funcional en pantalla**: apunta al televisor o monitor directamente desde el teléfono o ratón sin necesitar barra sensora USB.
- **Instalación rápida (1 clic):** en la pestaña **Controles → Teléfono con PepoMote** de `WuhuCompiled.exe`, puedes pulsar **"Instalar PepoMote automáticamente"** para descargarlo directamente desde su lanzamiento oficial en **[GitHub — PepoTechYT/PepoMote](https://github.com/PepoTechYT/PepoMote/releases)** (licencia `GPL-3.0-or-later`), o descargarlo manualmente por separado.

---

## Instalación Rápida (Windows x64)

1. Descarga **`WuhuCompiled-v1.0.1-Windows-x64.zip`** desde la sección **[Releases](https://github.com/franalepe/WuhuCompiled/releases/latest)**.
2. Descomprime el archivo en cualquier carpeta (conservando `WuhuCompiled.exe` y `port_pc/` juntos).
3. Abre **`WuhuCompiled.exe`**, entra en la pestaña **Disco**, selecciona tu copia legal `.rvz` / `.iso` / `.wbfs` y pulsa **Verificar / Extraer Particiones**.
4. Vuelve a **Canales** y pulsa **Comenzar**. *(Para futuras actualizaciones, usa directamente la pestaña **Actualiz.** dentro del lanzador: renueva los binarios en segundos sin recompilar ni tocar tus partidas.)*

### ROMs / Discos Compatibles (Región USA / NTSC-U)
> [!NOTE]
> **¿Sirve cualquier ROM?** **No.** A diferencia de un emulador tradicional, la recompilación estática compila las direcciones y funciones exactas del ejecutable (`main.dol`) de una región y compilación concreta, por lo que **debes usar discos de región USA (NTSC-U)** en formato **`.rvz`**, **`.iso`** o **`.wbfs`**:
> - **Opción recomendada (Todo-en-1):** **`Wii Sports + Wii Sports Resort (USA)` — ID `SP2E01`** (por ejemplo `Wii Sports + Wii Sports Resort (USA) (En,Fr,Es).rvz`). Con este único archivo el lanzador genera automáticamente los tres canales (`Canal 2-en-1`, `Wii Sports` y `Wii Sports Resort`).
> - **Discos individuales USA:** **`Wii Sports (USA)` (`RSPE01`, Rev 0)** y **`Wii Sports Resort (USA)` (`RZTE01`, Rev 0)**.
> - **No compatibles actualmente:** versiones **PAL / Europa** (`RSPP01`, `RZTP01`, `SP2P01`) ni **Japón** (`RSPJ01`, `RZTJ01`), ya que sus binarios PowerPC tienen otro mapa de memoria y direcciones distintas a las DLLs recompiladas.
> - **Sobre el idioma de *Wii Sports*:** el sistema Wii (`SYSCONF`) viene configurado en español, por eso ***Wii Sports Resort* funciona en español (`SU/`)**; en cambio, ***Wii Sports* (`RSPE01` USA, incluso dentro del disco 2-en-1 `SP2E01`) solo incluye textos en inglés (`US/`)** de fábrica en Nintendo, por lo que por ahora ese título corre únicamente en inglés. Más adelante planeamos añadir soporte multi-idioma / edición europea (`PAL`).

### Atajos dentro del juego
- **`ESC` / `F2`**: Abrir o cerrar el Centro de Control Wii In-Game
- **`F3`**: Mostrar / ocultar contador de FPS y velocidad (%)
- **`F11` / `Alt+Enter`**: Alternar pantalla completa
- **`M`** *(en el lanzador)*: Silenciar / activar música del menú

---

## Estructura del Repositorio

```text
├── assets/          # Logo, banner y capturas del port
├── chassis/         # Parches al chasis Dolphin/ModernGekko (FrameInterpolator, caché sombra EFB, Overlay ESC/F2, PlatformWin32)
├── include/         # Cabeceras públicas de ModernGekko
├── recompiler/      # DolRecomp (desensamblador, análisis de bloques PPC y emisor C estático)
├── runtime/         # GXRuntime (runtime nativo PowerPC / GX / Paired-Singles)
├── src/             # Núcleo host de arranque ModernGekko
└── tools/           # Lanzador WuhuCompiled (SDL3 + Dear ImGui + extractor DiscIO + motor waveOut BRSTM)
```

> **Nota sobre compilación:** Los módulos recompilados (`gRSPE01_recomp.dll`, `gRZTE01_recomp.dll`, `gSP2E01_recomp.dll`) se distribuyen listos para ejecutar en el paquete compilado de [Releases](https://github.com/franalepe/WuhuCompiled/releases).

---

## Actualizaciones y Hoja de Ruta

### Versión actual — `v1.0.1`
- **Rendimiento CPU nativo al 98–100% constante (adiós tirones en Ping-Pong):**
  - Tabla de páginas rápida pre-sustraída (`base + addr` en una sola instrucción x86-64 sin máscaras ni comprobación por página) y DLLs compactas optimizadas (`-O2` SSE2 genérico compatible con cualquier PC x64: `gRZTE01_recomp.dll` reducida de `116 MB` a `88 MB` para mejor caché L1i).
  - Bucle de ráfaga interno de hasta `8,192` ciclos, inline de rutinas calientes del kernel Revolution OS (`OSDisable/Enable/RestoreInterrupts`, `DCFlush/StoreRange`, `__OSSystemCall`, `savegpr/restgpr`, `PSVECAdd`, `memcpy`), `FastCheckGatherPipe`, caché de modo `FPSCR` y `timeBeginPeriod(1)` en Windows.
- **15 resoluciones para todo tipo de monitores (Lanzador + Menú In-Game `ESC`/`F2`):** `Auto`, `480p`, `720p`, `1366×768` (Laptop), `1600×900` (900p), `1680×1050`, `1080p`, `1920×1200`, `2560×1080` (Ultrawide), `1440p`, `3440×1440` (Ultrawide), `3200×1800`, `4K`, `5K` y `8K`, sincronizadas y persistentes en vivo.
- **Teclado y Ratón arreglados + interruptor de Nunchuk en vivo:** por defecto ya no fuerza el Nunchuk conectado (permitiendo jugar Ping-Pong, Esgrima, Bolos, Golf, Baloncesto y Frisbee sin avisos de desconexión), e incluye casilla **"Conectar Nunchuk"** tanto en el lanzador como en el menú In-Game (`ESC`/`F2`) para Boxeo, Arco, Ciclismo y Moto de Agua.
- **Corrección del Selector 2-en-1 (`SP2E01`):** solucionado el bloqueo en negro al arrancar el menú oficial 2-en-1 (`dcbf`/`dcbst`/`dcbi` avanzando `pc`) y las resoluciones nuevas en el ejecutor `moderngekko-run.exe`.
- **Interpolación Vulkan sin ghosting en menús:** muestreo puntual de vectores de movimiento, cuadrícula más fina (`w/3 × h/3`), bloqueo de textos/píxeles estáticos y corte estricto anti-estelas al mover rápido el puntero Wii.
- **Lanzador con pestaña `Actualiz.` e instalador de PepoMote:** comprobación y actualización directa desde GitHub Releases en segundos (conservando `extracted/` y partidas) + instalación automática en 1 clic de [PepoMote](https://github.com/PepoTechYT/PepoMote).

### `v1.0.0`
- Lanzamiento inicial con recompilación estática de *Wii Sports* (`RSPE01`), *Wii Sports Resort* (`RZTE01`) y Selector 2-en-1 (`SP2E01`).
- Lanzador nativo estilo Menú Wii con extractor 3-en-1 y audio `.brstm`.
- Interpolación de sub-frames en Vulkan (>60 FPS con física determinista a 60 Hz), caché sombra EFB lock-free para `GXPeekZ` y menú rápido In-Game (`ESC` / `F2`).

### Próximamente (Roadmap)
- **Multi-idioma para *Wii Sports*:** soporte para edición PAL (`RSPP01`) / parches de idioma para tener *Wii Sports* también en español y otros idiomas, igual que *Resort*.

---

## Créditos y Transparencia Técnica

- **Base de recompilación estática:** [ExpansionPak / ModernGekko](https://github.com/ExpansionPak), [ExpansionPak / DolRecomp](https://github.com/ExpansionPak) y [aharonahdoot / RecompCore](https://github.com/aharonahdoot/RecompCore).
- **Chasis gráfico, audio y DiscIO:** [Dolphin Emulator Project](https://dolphin-emu.org/).
- **Mando virtual Wii MotionPlus & IR (DSU):** [PepoTech / PepoMote](https://github.com/PepoTechYT/PepoMote) (`GPL-3.0-or-later`), por hacer posible jugar con el teléfono como un Wii Remote completo incluyendo puntero.
- **Ingeniería de optimización, UI e integración:** La investigación estática del cuello de botella `GXPeekZ` en *Resort*, la caché sombra EFB lock-free, el pipeline de interpolación sub-frame Vulkan, el lanzador Wii, el Centro de Control In-Game (`ESC`/`F2`) y la orquestación de compilación fueron desarrollados e integrados mediante **ingeniería asistida por agentes de IA** bajo dirección, pruebas en hardware real y diseño funcional de [@franalepe](https://github.com/franalepe).

---

## Licencia

Distribuido bajo la licencia **GNU General Public License v3.0 (`GPL-3.0-or-later`)** en compatibilidad con **ModernGekko**, **DolRecomp** y **Dolphin**. Consulta [LICENSE](LICENSE) para más detalles.
