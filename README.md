# DeS engine for mobile

Порт Demon's Souls (PS3) на Android, цель — Samsung Galaxy A51 (Exynos 9611, Mali-G72, Vulkan 1.1).
Это не эмулятор: код игры с **вашего** диска переводится на компьютере в нативную программу для ARM64.
Файлов игры в репозитории нет, и готовый APK публиковать нельзя: в нём код с вашего диска.

Основан на [demons-souls-recomp](https://github.com/timboat/demons-souls-recomp) и
[ps3recomp](https://github.com/sp00nznet/ps3recomp).

## Состояние

Проверено на Galaxy A51 с европейским диском (BLES-00932): игра запускается, загружает сохранение и играется
в обучении. Частота кадров там **около 20 fps**, цель — 30. Упор в процессор, а не в видеокарту.

## Что нужно

- Windows 10/11 x64 и 40 ГБ свободного места на время сборки;
- ваш образ диска Demon's Souls;
- телефон с Android 10+, Vulkan 1.1 и отладкой по USB, около 3 ГБ свободного места на нём.

## Установка

1. Запустите `DemonsSoulsLauncher.exe` (или `SETUP.bat`) и укажите образ диска.
2. Подключите телефон и откройте в лаунчере страницу Android (или запустите `ANDROID.bat`): он соберёт
   приложение, установит его и скопирует файлы игры.

На первом экране приложения выбираются частота кадров, разрешение и место хранения игры (телефон или SD-карта).
Подробности, настройки и замеры: [docs/ANDROID.md](docs/ANDROID.md).

## Управление

Стик появляется там, где вы коснулись левой части экрана, и стоит на месте. Уведите палец далеко за кольцо, и
персонаж побежит. Правая часть экрана поворачивает камеру. Кнопка **EDIT** открывает редактор раскладки.

## Папки

| Папка | Что в ней |
|---|---|
| `android/` | приложение, его сборка и установка на телефон |
| `patches/` | правки движка ps3recomp и переведённого кода игры |
| `project/` | сборка игры и её дополнения |
| `setup/`, `tools/` | подготовка диска, перевод кода, данные для телефона |
| `mac/launcher/` | лаунчер для Windows (папка названа так в исходном проекте) |
| `mac/tests/` | проверки общего кода движка |
| `linux/native/input.toml` | раскладка геймпада, её использует и Android |
| `translations/`, `mods/`, `models/`, `textures/` | переводы и моды |
| `docs/NOTES.md` | журнал исходного проекта |

## Авторы и лицензия

Исходный порт и все его участники: [docs/CREDITS.md](docs/CREDITS.md).

- [ps3recomp](https://github.com/sp00nznet/ps3recomp) by Ned Heller / sp00nznet (MIT): the recompiler and runtime.
- [RPCS3](https://rpcs3.net): its public source provides the PS3 keys; it is the decryption fallback and the
  reference for PS3 behaviour.
- erikomis: the macOS build and launcher.
- *PC Remaster* is by fromsoftserve. *Omnidirectional Roll* is by hamzafallahi
  ([DeS-OmniRoll](https://github.com/hamzafallahi/DeS-OmniRoll), MIT,
  [notice](docs/third_party/DeS-OmniRoll-LICENSE.txt)); the port carries its code rebuilt in C.

This repo's code and patches are MIT-licensed ([LICENSE](LICENSE)). Demon's Souls is © Sony Interactive
Entertainment / FromSoftware. This project is not affiliated with or endorsed by them and contains none of
their files. Buy the game and dump your own disc.
