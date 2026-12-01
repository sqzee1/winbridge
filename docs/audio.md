# Áudio (fase 8f)

O som de um programa Windows sai pelo servidor de áudio do host. As DLLs são PE próprias; o host só abre streams.

## Camadas

| Onde | O que faz |
|---|---|
| `src/wbcore/audio.c`, `include/wb/audioinfo.h` | backend no host, chamado por `NtWbUnixCall(WB_UNIX_AUDIO)` |
| `dlls/winmm/wave.c` | `waveOut*` / `waveIn*` |
| `dlls/mmdevapi/` | WASAPI: `IMMDeviceEnumerator`, `IMMDevice`, `IAudioClient3`, render/capture, relógio, volumes, sessão |
| `dlls/ole32/com.c` | `CoCreateInstance` / `CoGetClassObject` reais (registro `InprocServer32` + tabela embutida) |
| `dlls/msacm32/` | ACM só com o conversor PCM |
| `dlls/msdmo/`, `dlls/mfplat/`, `dlls/evr/` | o que o Studio importa de DMO e Media Foundation, sem pipeline |

## Backend do host

`audio.c` carrega `libpulse-simple.so.0` por `dlopen`. Isso cobre PulseAudio e PipeWire (pelo `pipewire-pulse`, padrão no CachyOS) e o servidor do WSLg (`PULSE_SERVER=unix:/mnt/wslg/PulseServer`). Não há headers pulse no build: os protótipos estão declarados à mão.

Funções (`WB_AUDIO_*`): `PROBE`, `OPEN`, `WRITE`, `READ`, `DELAY`, `DRAIN`, `FLUSH`, `CLOSE`. O `PROBE` roda uma vez e abre um stream de teste. Se o playback abre, o backend é pulse. A captura é testada à parte; sem ela, `in_channels = 0` e o programa não vê microfone. O formato anunciado é sempre 48 kHz estéreo.

Sem servidor, ou com `WB_AUDIO=null`, entra o **dispositivo nulo**:
- consome os dados no ritmo do relógio monotônico;
- a escrita bloqueia quando passa do buffer;
- a captura devolve silêncio em tempo real.

Assim os programas avançam como se houvesse uma placa. Os testes não dependem de som.

Com pulse, o playback também nunca espera o servidor: o `WRITE` segue o mesmo relógio do dispositivo nulo e só põe os dados numa fila, e uma thread alimentadora por stream chama `pa_simple_write`. O `DELAY` vem desse relógio, e o lado do servidor do `FLUSH` roda na alimentadora. O servidor do WSLg às vezes para de consumir um stream, e então `pa_simple_write`, `pa_simple_get_latency` e `pa_simple_flush` esperam para sempre. Era o que segurava o Studio no File > Exit: o `Release` do `IAudioClient` esperava a render thread presa no write. Agora a fila descarta o mais antigo, e o `CLOSE` desiste de uma alimentadora presa depois de 1 s e deixa o stream com ela, que o libera se o write voltar. A captura usa o mesmo esquema ao contrário: a alimentadora chama `pa_simple_read` e põe na fila, e o `READ` segue o relógio, copia o que a fila tem e completa com silêncio. `WB_AUDIO_NAME` muda o nome do cliente no servidor (padrão: `WinBridge`).

## winmm

- Um dispositivo de saída e, se o host tem captura, um de entrada. `WAVE_MAPPER` cai neles.
- Cada handle tem uma worker thread que passa fatias de 10 ms ao host, com um buffer de 50 ms no host.
- `WOM_DONE` sai quando o host aceitou os dados. `waveOutClose` faz `DRAIN` antes de fechar.
- Callbacks: function, event, window e thread. O `user32` é carregado sob demanda, então o `winmm` não depende dele.
- O stream de captura só existe entre `waveInStart` e `waveInStop`/`waveInReset`.
- Handles ficam num registro de dispositivos abertos. Um id passado onde cabia um handle, ou um handle já fechado, dá `MMSYSERR_BADDEVICEID`/`INVALHANDLE` sem ser desreferenciado.

## WASAPI

**Dispositivos:**
- `CLSID_MMDeviceEnumerator` vem do `mmdevapi.dll`, pelo `CoCreateInstance`.
- Um endpoint de render ("Speakers (WinBridge Audio)"); o de captura só existe se o host tem.
- Ids no formato do Windows: `{0.0.0.00000000}.{guid}` e `{0.0.1.00000000}.{guid}`.
- O property store tem `FriendlyName`, `DeviceDesc`, `InterfaceFriendlyName`, `FormFactor`, `PhysicalSpeakers`, `EndpointGUID` e `DeviceFormat`.

**`IAudioClient3`:**
- Só modo compartilhado; exclusivo dá `AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED`.
- O mix format é float32 `WAVEFORMATEXTENSIBLE` com a taxa e os canais do host.
- Outro formato PCM ou float só é aceito com `AUTOCONVERTPCM`, como no Windows; o servidor do host faz a conversão.
- Período de 10 ms. O buffer tem a duração pedida, no mínimo dois períodos.

**Render:**
- Ring buffer com uma worker que entrega um período por vez ao host. O stream bloqueante do host dá o ritmo.
- Em modo evento, o evento é sinalizado uma vez por período.
- `GetCurrentPadding` é o que ainda não foi entregue.
- `Reset` usa um contador de geração, para a worker não escrever dados velhos.

**Captura:** abre o stream do host só no `Start`.

**Relógio:** `IAudioClock` conta em bytes por segundo (a frequência) a partir do que o host já tocou: escrito menos o delay.

**Volumes:** `ISimpleAudioVolume`, `IAudioStreamVolume`, o volume da sessão e o `IAudioEndpointVolume` são aplicados aos samples antes do host.

Diferenças conhecidas para o Windows:
- Um segundo `Initialize` no mesmo cliente dá `AUDCLNT_E_ALREADY_INITIALIZED` e o cliente continua usável. O Windows invalida o cliente nesse caso.
- Não há notificações de troca de dispositivo padrão.

## msacm32, DMO e Media Foundation

**`msacm32`:** só o conversor PCM. Converte entre u8, s16, s24, s32 e float, mono e estéreo, na mesma taxa; o resto dá `ACMERR_NOTPOSSIBLE`. Estéreo para mono soma os canais e satura, como o conversor do Windows. A conversão para inteiro arredonda para baixo, igual ao shift do Windows. `ACMSTREAMHEADER` é `pack(1)` (124 bytes em x64).

**`msdmo`:** as funções de `DMO_MEDIA_TYPE`. `DMOEnum` não acha nada.

**`mfplat`:**
- `MFStartup` e `MFShutdown`.
- `MFTEnum`/`MFTEnumEx` sem resultados, como num Windows sem codecs. O Studio e o Chromium caem nos codecs próprios.
- `MFCreateMemoryBuffer` e `MFCreateAlignedMemoryBuffer` reais.
- O resto (atributos, media types, samples, `MFCreateDXGIDeviceManager`) dá `E_NOTIMPL`, até um alvo precisar de pipeline.

**`evr`:** só o export que o Studio importa, com `E_NOTIMPL`.

## Teste

`tests/audio_basic.c`: 62 checks. A saída é idêntica à do Windows 11 nativo, normal e relocado, no pulse do WSLg e com `WB_AUDIO=null`. Cobre:
- playback por `waveOut` com callbacks, posição, reset e close duplo;
- consistência de `waveIn` (sem abrir microfone);
- WASAPI: endpoints, ids, property store, erros de `Initialize`, render guiado por evento com 30 períodos, relógio, stop/reset, volume e `AUTOCONVERTPCM`;
- conversão PCM do ACM.

Nada que dependa do hardware é impresso; só passa por checagens de sanidade.
