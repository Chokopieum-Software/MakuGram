# MakuGram для Linux x86_64

Это тестовая сборка Debug. CMake использует встроенные учётные данные Telegram
(`TDESKTOP_API_TEST=ON`, API ID `17349`). Telegram ограничивает вход с этим
ключом. В Debug по умолчанию включены диагностические журналы. Используйте
тестовый аккаунт и не публикуйте журналы с личными данными.

## Установка

1. Установите Flatpak средствами своего дистрибутива.
2. Откройте [MakuGram Flatpak в GitHub Actions](https://github.com/Chokopieum-Software/MakuGram/actions/workflows/flatpak.yml).
   Выберите успешный запуск нужной ветки и скачайте артефакт
   `MakuGram-Flatpak-x86_64-test`. Для скачивания нужен вход в GitHub.
3. Распакуйте ZIP и выполните в каталоге с файлами

```sh
sha256sum -c MakuGram-x86_64.flatpak.sha256
flatpak remote-add --user --if-not-exists flathub https://flathub.org/repo/flathub.flatpakrepo
flatpak install --user ./MakuGram-x86_64.flatpak
flatpak run io.github.Chokopieum_Software.MakuGram
```

Ярлык называется MakuGram. Профиль находится в
`~/.var/app/io.github.Chokopieum_Software.MakuGram/`. Пакет использует GNOME 50,
поддерживает Wayland и X11. Прямой доступ к домашнему каталогу и ко всем
устройствам не запрашивается. Выбор файлов зависит от порталов рабочего стола.

Сборки распространяются как отдельные файлы. Для обновления закройте клиент,
скачайте новый артефакт и повторите проверку и установку. Кнопка проверки
обновлений открывает GitHub Actions. Артефакт хранится 14 дней.

## Сборка из исходников

В Linux x86_64 понадобятся Git, Python 3, Docker, binutils, Flatpak,
flatpak-builder и desktop-file-utils. В корне репозитория выполните

```sh
git submodule update --init --recursive
flatpak remote-add --user --if-not-exists flathub https://flathub.org/repo/flathub.flatpakrepo
Telegram/build/flatpak/build.sh
Telegram/build/flatpak/package.sh
```

Первый скрипт собирает приложение и TelegramWidgetHelper в закреплённом по
SHA-256 образе Telegram Desktop. По умолчанию используются четыре параллельных
задания. При нехватке памяти задайте `JOBS=2` перед запуском первого скрипта.
Второй скрипт устанавливает среду выполнения и SDK из Flathub, создаёт
`out/flatpak/MakuGram-x86_64.flatpak` и соседний файл с контрольной суммой.

В GitHub Actions сборка запускается при изменениях перечисленных в
[workflow](../.github/workflows/flatpak.yml) файлов в ветках `build/flatpak`
и `makugram`. Ручной запуск через **Run workflow** станет доступен, когда
workflow появится в основной ветке. Перед загрузкой артефакта CI устанавливает
пакет и проверяет появление окна под Xvfb без сети и авторизации в Telegram.
