# GUI (fase 7)

A fase 7 traz janelas Windows para o Wayland. Ela tem três partes:

- **7a** ✅: fundação.
- **7b**: controles, diálogos, menus, recursos e clipboard.
- **7c**: `opengl32` sobre EGL, Qt, DPI e subsurfaces.

Este documento descreve a 7a.

## Camadas

```
 programa Windows
   user32.dll (PE)   classes, CreateWindow, mensagens, DefWindowProc, BeginPaint, DrawText, wsprintf
   gdi32.dll  (PE)   objetos GDI (handles por processo), DCs, desenho BGRX, bitmaps, fontes
        | NtUser* / NtGdiWb* (spec/ntsvc.spec, serviços 62-95)
 winbridge (host)
   src/wbcore/window.c   o "win32k": classes, árvore de janelas, filas por thread, timers,
                         regiões de update, foco/ativação/captura, superfícies
        | dlopen na primeira janela mostrada ou no primeiro pedido de texto
   winbridge-gui.so      src/gui/wayland.c (xdg_toplevel, wl_shm, ponteiro, teclado xkb)
                         src/gui/text.c    (fontconfig + FreeType)
```

Programas de console nunca carregam libwayland nem FreeType.

### Como os papéis se dividem

O host faz o papel do `win32k.sys`. Os procedimentos de janela rodam no lado PE:

- O host guarda o estado: classes, janelas, filas e pixels.
- O `user32` chama o `WndProc`, como no Windows.

## Mensagens

- **Fila por thread.** A ordem de retirada é a do Windows: mensagens enviadas, depois as postadas e as de input (por ordem de chegada), depois `WM_QUIT`, `WM_PAINT` e por fim `WM_TIMER`.
- **`SendMessage` entre threads.** O `NtUserSendMessage` devolve um destes resultados:
  - LOCAL: o `user32` chama o proc direto.
  - INCOMING: chegou um send de outra thread enquanto esta esperava. A thread despacha a mensagem, responde com `NtUserReplyMessage` e continua esperando.
  - DONE: o resultado chegou.

  O `GetMessage` também despacha as mensagens enviadas antes de retornar.
- **Unicode por dentro.** Todo o tráfego no host é UTF-16:
  - O `user32` registra no `wininfo` quais janelas são ANSI e converte W↔A nos pontos que importam: `WM_NCCREATE`/`WM_CREATE` (CREATESTRUCT), `WM_SETTEXT`, `WM_GETTEXT` e as mensagens de caractere.
  - `IsWindowUnicode` reflete a classe, ou o último `SetWindowLongPtr(GWLP_WNDPROC)` W ou A.
- **Espera.** `MsgWaitForMultipleObjectsEx` espera o evento da fila (`WB_TS_QUEUE_EVENT`) junto com os handles do chamador. O timeout é limitado pelo próximo timer (`WB_TS_NEXT_TIMER`), então timers acordam a espera.
- **Timers.** `SetTimer`/`KillTimer` funcionam com janela ou sem janela (id gerado). Com `TIMERPROC`, quem chama o proc é o `DispatchMessage`.

## Criação e destruição

### CreateWindowEx

Manda a mesma sequência do Windows:

1. `WM_GETMINMAXINFO`
2. `WM_NCCREATE`
3. `WM_NCCALCSIZE`
4. `WM_CREATE`
5. `WM_SIZE`
6. `WM_MOVE`
7. `ShowWindow`, se havia `WS_VISIBLE`.

### DestroyWindow

1. `WM_DESTROY`, de cima para baixo.
2. Destruição dos filhos e das janelas possuídas (owned).
3. `WM_NCDESTROY`.
4. Remoção no host.

## Pintura

- **Regiões de update.** `InvalidateRect`/`ValidateRect` acumulam a região de update de cada janela. `WM_PAINT` é sintetizado quando não há outra mensagem.
- **BeginPaint.** Devolve um DC da janela recortado ao `rcPaint`. Antes, manda `WM_ERASEBKGND` se `fErase` estiver ligado; o `DefWindowProc` pinta com o brush da classe.
- **EndPaint.** Faz flush da superfície.
- **Superfície.** Cada top-level tem uma superfície BGRX em memória compartilhada deste processo (`NtUserGetSurface`). Os DCs de janela do `gdi32` desenham direto nela e somam ao retângulo sujo. O `NtUserFlushSurface` copia esse retângulo para o buffer `wl_shm` (XRGB8888) e faz `damage` + `commit`.
- **Formato de pixel.** É o do GDI do Windows: BGRX com o byte alto 0, tanto nos DIBs quanto em `GetPixel`/`SetPixel`.

## gdi32

- **Objetos.** Ficam numa tabela de handles por processo, dentro da DLL: pens, brushes sólidos, fontes, bitmaps (DDB e DIB section), regiões retangulares e DCs (de janela e de memória).
- **Desenho.** `PatBlt`, `BitBlt`/`StretchBlt` com ROPs comuns, `MoveTo`/`LineTo`, `Rectangle`, `Ellipse`, `Polygon`/`Polyline`, `SetPixel`/`GetPixel`, `SetDIBits`/`GetDIBits`/`StretchDIBits`.
- **Estado do DC.** `Save`/`RestoreDC`, origem de viewport e janela, clipping retangular.
- **Texto.** O host rasteriza: `NtGdiWbFontMetrics`, `NtGdiWbTextExtent`, `NtGdiWbTextRender`.
  - O `gdi32` recebe bitmaps de cobertura e compõe com a cor do texto.
  - Respeita `SetBkMode`/`SetBkColor`/`SetTextAlign`.
  - Os nomes genéricos (`MS Shell Dlg`, `Segoe UI`, `Arial`…) viram famílias do fontconfig.

## Input

O driver Wayland roda uma thread de eventos que entrega input ao host:

- **Ponteiro.** Vira `WM_MOUSEMOVE`, `WM_[LRM]BUTTON(DOWN|UP|DBLCLK)` e `WM_MOUSEWHEEL`, com a captura (`SetCapture`) respeitada.
- **Teclado.**
  - O keymap xkb vem do compositor. Os códigos evdev viram VK do Windows.
  - O host mantém o estado das teclas (`GetKeyState`, `GetAsyncKeyState`, `GetKeyboardState`).
  - Cada tecla gera `WM_KEYDOWN`/`WM_KEYUP` (`WM_SYSKEY*` com Alt). O `TranslateMessage` gera `WM_CHAR` a partir do UTF-32 do xkb.
  - O auto-repeat roda num timerfd no driver, com a taxa e o atraso informados pelo compositor.
- **Janela.** O `configure` do `xdg_toplevel` vira `SetWindowPos` (`WM_SIZE`) e ativação (`WM_ACTIVATE`, foco). O `close` vira `WM_SYSCOMMAND(SC_CLOSE)`, que vira `WM_CLOSE`.

## Limites da 7a

- **Sem área não-cliente.** O compositor desenha a moldura, ou ninguém desenha; client = window e `AdjustWindowRect` não muda o retângulo.
- **Janelas filhas.** Desenham na superfície do top-level sem recorte contra as irmãs e não recebem mouse próprio. Isso fica para a 7b/7c, com subsurfaces.
- **Regiões são retângulos** (bounding box).
- **Fixos:** DPI fixo em 96. Cursores e ícones são placeholders.
- **`MessageBox`** escreve no stderr e devolve o primeiro botão; os diálogos reais chegam na 7b.
- **`SetParent`** é stub.

## Testes

- **Suíte automática.** `tests/gui_basic.c` tem 86 checks e roda dentro do `make test` com `WB_NO_DISPLAY=1`: sem display, mas com FreeType. Cobre:
  - classes e ordem das mensagens de criação
  - texto e longs da janela, filhos
  - post/peek com filtro, `SendMessage` entre threads, ordem do `WM_QUIT`
  - `MsgWait`, timers e `TIMERPROC`
  - pintura com conferência de pixels, DC de memória, ROPs
  - texto (extent, métricas, `DrawText`)
  - janelas ANSI, `wsprintf`, `RegisterWindowMessage`
  - ordem da destruição
- **Demo manual.** `tests/gui_demo.c` abre uma janela real:
  ```sh
  ./build/winbridge build/tests/gui_demo.exe
  ```
  Digitar edita o texto, clicar desenha quadrados, Esc ou fechar sai, e um timer anima uma barra. No WSLg, `WAYLAND_DEBUG=1` mostra o `set_title`, o buffer 640x400 e cerca de 30 commits com damage por segundo.
