<img src="docs/readme/header.ru.svg" alt="The Forest: игра с ПК, родная для iPhone. Неофициальный порт." width="100%">

<p align="center"><a href="README.md">English</a> · <b>Русский</b></p>

<p align="center">
  <img alt="iOS 17+" src="https://img.shields.io/badge/iOS-17%2B-22302d?style=for-the-badge&labelColor=0b1413&color=22302d">
  <img alt="Версия 0.38" src="https://img.shields.io/badge/версия-0.38-22302d?style=for-the-badge&labelColor=0b1413&color=22302d">
  <img alt="Статус: бета" src="https://img.shields.io/badge/статус-бета-22302d?style=for-the-badge&labelColor=0b1413&color=22302d">
  <img alt="Metal" src="https://img.shields.io/badge/графика-Metal-22302d?style=for-the-badge&labelColor=0b1413&color=22302d">
</p>

<br>

<p align="center">Неофициальный порт ПК-версии The Forest на iPhone, со своим лаунчером и сенсорным управлением.<br>Основа: <a href="https://github.com/VinTeRuS/mafia2-re">mafia2-re</a>, автор <b>VinTeRuS</b>.</p>

<h3 align="center">Код самой игры, <b>переведённый на C</b> и собранный под процессор iPhone.<br>Игра нужна <b>своя, купленная</b>. Файлов игры здесь <b>нет</b>.</h3>

<br>

## Что умеет

<table>
<tr><td width="42%" align="center"><img src="docs/readme/phone-installed.png" alt="Лаунчер, игра загружена" width="270"></td><td width="58%" valign="middle"><sub><code>01 / 06</code></sub><h3>Свой лаунчер</h3><p>Вход в Steam, загрузка, игра. Пока игра скачивается, холм на экране загорается от подножия к вершине.</p><ul><li>Проверяет, что игра куплена на вашем аккаунте</li><li>Пароль уходит только в Steam и не сохраняется</li><li>Ключ входа лежит в Связке ключей этого iPhone</li></ul></td></tr>
<tr><td width="58%" valign="middle"><sub><code>02 / 06</code></sub><h3>Ваша копия прямо из Steam</h3><p>Скачать нужно 2,1 ГБ, на телефоне игра займёт 6 ГБ. Компьютер для файлов игры не нужен.</p><ul><li>Пауза и продолжение в любой момент</li><li>Каждый кусок проверяется до записи</li><li>Повреждённые файлы находятся и скачиваются заново</li></ul></td><td width="42%" align="center"><img src="docs/readme/phone-download.png" alt="Загрузка, 43 %" width="270"></td></tr>
<tr><td width="42%" align="center"><img src="docs/readme/phone-settings.png" alt="Настройки графики, три готовых набора" width="270"></td><td width="58%" valign="middle"><sub><code>03 / 06</code></sub><h3>Три набора или свой</h3><p>«Быстро», «Баланс», «Красиво» и одиннадцать настроек под ними, от 450 до 1080 строк.</p><ul><li>Ровный темп: игра держит 60, 40 или 30</li><li>Умное увеличение, в том числе MetalFX</li><li>Тени, трава, свет, текстуры, физика</li></ul></td></tr>
<tr><td width="46%" valign="middle"><sub><code>04 / 06</code></sub><h3>Управление под пальцы</h3><p>Слева стик, справа камера. Свои кнопки для мира, рюкзака, книги и меню.</p><ul><li>Можно целиться во время удара</li><li>Каждую кнопку можно сдвинуть и увеличить</li><li>Раскладка для левшей</li></ul></td><td width="54%" align="center"><img src="docs/readme/controls.jpg" alt="Сенсорное управление поверх леса" width="460"></td></tr>
<tr><td width="54%" align="center"><img src="docs/readme/book.jpg" alt="Книга выживания" width="460"></td><td width="46%" valign="middle"><sub><code>05 / 06</code></sub><h3>Экраны самой игры, только крупнее</h3><p>Меню, настройки и индикатор раскладываются под телефон прямо во время игры. Файлы игры не меняются.</p><ul><li>Индикатор не прячется под кнопками</li><li>Картинка не заходит под Dynamic Island</li><li>Языки самой игры, русский тоже есть</li></ul></td></tr>
<tr><td width="46%" valign="middle"><sub><code>06 / 06</code></sub><h3>Одиночная игра</h3><p>Лес, пещеры, стройка, крафт, каннибалы, сохранения и звук.</p><ul><li>Direct3D 9 рисуется через Metal</li><li>Звук FMOD тоже переведён на C</li><li>Дальние модели рисуются проще</li></ul></td><td width="54%" align="center"><img src="docs/readme/village.jpg" alt="Деревня в лесу" width="460"></td></tr>
</table>

<sub>Лаунчер и кнопки нарисованы кодом самого приложения. Кадры игры сняты на Mac с тем же портом, кнопки наложены на один из них.</sub>

## Как это устроено

<img src="docs/readme/pipeline.ru.svg" alt="Игра: TheForest32.exe, код на C, arm64. Скрипты: C# собирает Mono игры, дальше C или интерпретатор. Картинка: Direct3D 9, DXVK, MoltenVK, Metal." width="100%">

Программа и её библиотеки заранее переводятся из x86 в C. C# игры собирает её собственный Mono, как на Windows, но результат не исполняется напрямую: вместо него работает заранее готовый код на C или интерпретатор. Поэтому JIT приложению не нужен. Вокруг игры стоит маленькая своя Windows: память, потоки, файлы, окно и ввод.

Подробнее, на английском: [как работает порт](docs/PORT.md) · [заметки разработчика](docs/RESUME.md) · [лаунчер](ios/launcher/README.md) · [управление](ios/controls/README.md)

## Что готово, а что нет

| | |
| --- | --- |
| **Работает** | Одиночная игра: графика, звук, сохранения, сенсорное управление |
| **Проверено** | 0.38 на Mac. Прежние версии на iPhone 16 Pro Max; 0.38 на телефоне пока не подтверждена |
| **Ещё в работе** | FPS на горячем телефоне и короткие подвисания |
| **Нет** | Сетевой игры, функций Steam и VR |

> [!NOTE]
> Лаунчер пока только на русском. Кнопки на русском и английском.

## Как собрать

Готового приложения для скачивания нет и не будет: в нём был бы код, полученный из игры. Вы собираете его на своём Mac из своей копии.

<table><tr>
<td width="33%" valign="top"><h1>01</h1><b>Подготовить</b><br><sub>Mac с Apple silicon, Xcode, Python с pefile и capstone, Ghidra и ваша Windows-версия игры.</sub></td>
<td width="33%" valign="top"><h1>02</h1><b>Перевести</b><br><sub>Списки функций выгружает <a href='tools/ghidra/ExportFunctions.java'>скрипт для Ghidra</a>, затем <code>tools/regen.sh</code> пишет код на C в <code>build/</code>. В git он не попадает.</sub></td>
<td width="33%" valign="top"><h1>03</h1><b>Собрать и поставить</b><br><sub><code>tools/launcher-app.sh</code> делает IPA. Установите его своим способом подписи или через LiveContainer.</sub></td>
</tr></table>

```bash
FOREST_GAME="$HOME/TheForest-data/game" tools/regen.sh
```

```bash
sh tools/launcher-app.sh ios
```

> [!IMPORTANT]
> Это пока не сборка в одну кнопку. Сначала собираются SDL, MoltenVK и DXVK, как в [mafia2-ios](https://github.com/dedsec-reth0/mafia2-ios), а на DXVK ставится [этот патч](tools/patches/dxvk-forest.patch). Перевод подходит к одной точной сборке игры. Для полной скорости скрипты нужно ещё записать на Mac: см. [заметки](docs/RESUME.md).

## Вопросы

<details><summary><b>Это эмулятор?</b></summary>

Нет. Программа заранее переведена на C и собрана под iPhone. Маленький интерпретатор исполняет только те скрипты, которые не были переведены.

</details>
<details><summary><b>Нужен джейлбрейк или JIT?</b></summary>

Нет. Но приложению нужен повышенный предел памяти, поэтому способ подписи должен сохранить его права (entitlements).

</details>
<details><summary><b>Какой нужен iPhone?</b></summary>

Порт делается под iPhone 16 Pro Max с 8 ГБ памяти. Другие модели не проверялись.

</details>
<details><summary><b>Можно отправить собранное приложение другу?</b></summary>

Пожалуйста, не надо. В нём код, полученный из игры. Каждый собирает из своей копии.

</details>
<details><summary><b>Безопасно ли входить в Steam?</b></summary>

Пароль шифруется ключом Steam и уходит только в Steam. Код лежит в <a href='ios/launcher/Launcher/Steam'>ios/launcher/Launcher/Steam</a>. Официального способа скачивать игры сторонними программами у Valve нет, поэтому вход может перестать работать.

</details>

## Авторы

- **[VinTeRuS](https://github.com/VinTeRuS)**, автор [mafia2-re](https://github.com/VinTeRuS/mafia2-re): переводчик x86, слой Windows и мост Direct3D 9, из которых вырос этот порт.
- **[dedsec](https://github.com/dedsec-reth0)**: этот порт на основе [mafia2-ios](https://github.com/dedsec-reth0/mafia2-ios). Здесь новые интерпретатор x86, C# без JIT, работа с Unity и FMOD, лаунчер, сенсорное управление и ускорение.
- [DXVK](https://github.com/doitsujin/dxvk), [MoltenVK](https://github.com/KhronosGroup/MoltenVK) и [SDL](https://libsdl.org).

Если берёте этот код, соблюдайте [условия VinTeRuS](https://github.com/VinTeRuS/mafia2-re#credits-and-forks): укажите автора со ссылкой, напишите, что изменили вы, не продавайте сборки и не публикуйте файлы игры и код из них. У mafia2-re нет стандартной открытой лицензии, поэтому и здесь она не заявлена.

---

<p align="center"><img src="docs/readme/icon.png" width="64" alt="Иконка приложения"></p>

<p align="center"><sub>Фанатский проект, не связан с Endnight Games и Valve. The Forest и графика игры на снимках принадлежат Endnight Games.<br>В этом репозитории нет файлов игры и кода, полученного из них.</sub></p>
