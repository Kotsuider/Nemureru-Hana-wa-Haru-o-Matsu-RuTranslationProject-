# Проект перевода Nemureru Hana wa Haru o Matsu на русский язык

Перевод визуальной новеллы **Nemureru Hana wa Haru o Matsu -spring come-** (眠れる花は春をまつ。 -spring come-) на русский язык.

## Статус

**Progress:**
`[▩▩▩▩▩▩▩▩▩▩□□□□□□□□□□] 50%`

- [x] Полный перевод
- [ ] Графика

## Установка патча

1. Установите оригинальную игру (`眠れる花は春をまつ。 -spring come-`).
2. Скопируйте в папку с игрой (оригинальные файлы игры не перезаписываются):
   - `patch\` — переведённые сцены (`*.dat`), `Gameexe.dat` и графика (`*.g00` в `patch\` или `patch\g00\`)
   - `version.dll`
   - `fontfix.ini`
   - `LoaderDll.dll`
   - `LocaleEmulator.dll`
3. Запустите `SiglusEngine.exe`.

> [!NOTE]
> Оригинальные `Scene.pck`, `Gameexe.dat` и файлы в `g00\` остаются нетронутыми — `version.dll` подгружает переведённые сцены, `Gameexe.dat` и `.g00` напрямую из папки `patch\`.
> Шрифт можно выбрать прямо в настройках игры — патч поддерживает кириллические и моноширинные/пропорциональные шрифты, установленные в системе.

## Сборка из исходников

### 1. Сценарий (`patch\*.dat`) и настройки (`patch\Gameexe.dat`)

Для сборки используется `siglus-ssu` (устанавливается отдельно из [siglus-ssu](https://github.com/Jirehlov/siglus-ssu)).

```bat
cd siglus-scripts
python scenario_md.py build
siglus-ssu -x Scene.translated.pck out_scenes --angou ..\Backup\Scene.pck
```

После распаковки скопируйте все файлы сцен `*.dat` (кроме `暗号.dat`) в `patch\` (или `patch\scene\`).

Сборка `Gameexe.dat`:

```bat
siglus-ssu -c --gei Gameexe.ini out_gei
copy /y out_gei\Gameexe.dat ..\patch\Gameexe.dat
```

Переведённую графику (`.g00`) можно класть в `patch\g00\` или прямо в корень `patch\`.

Подробнее о работе скриптов сборки см. в [siglus-scripts/README.md](siglus-scripts/README.md).

### 2. Библиотека совместимости (`version.dll`)

Сборка выполняется из `x86 Native Tools Command Prompt for VS`:

```bat
cd siglus-compat-src
build-x86.cmd
copy /y version.dll ..\version.dll
```

---

# Licenses, Credits & Disclaimers

## Original Game

**Nemureru Hana wa Haru o Matsu. -spring come- (眠れる花は春をまつ。 -spring come-)** is a visual novel by **130cm**. This patch is for the Windows release running on **SiglusEngine**. Rights to the original script, characters, artwork, music, voice recordings, and game code belong to their respective rights holders.

## Build Credits

- **siglus-ssu** is the SiglusEngine SceneScript Utility by Jirehlov ([siglus-ssu](https://github.com/Jirehlov/siglus-ssu)), used to decompile and compile `Scene.pck` and `Gameexe.dat`.
- **MinHook** is the minimalistic x86/x64 API hooking library by TsudaKageyu ([minhook](https://github.com/TsudaKageyu/minhook)), embedded in `siglus-compat-src/minhook` and distributed under the BSD 2-Clause License.
- **Locale Emulator** (`LoaderDll.dll`, `LocaleEmulator.dll`) by xupefei ([Locale-Emulator](https://github.com/xupefei/Locale-Emulator)), distributed under the GNU Lesser General Public License v3.0 (LGPL-3.0).

## Fan Patch Disclaimer

This is a free, unofficial fan translation patch. It requires an installed copy of the original game. The patch grants no rights to the original game materials.
