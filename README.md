# dash-learner

Geometry Dash (Geode mod) icin kucuk bir ogrenen bot. Kendi olumlerinden cikarip
spike/saw gibi tehlikelere karsi ne zaman ziplamasi (cube), ne zaman yukselmesi
(ship) ve ne zaman bir kuyruk atmasi (ufo) gerektigini ogrenir. Ogrenilen tablo
diskte saklanir, boylece seviyeler arasi tasinir.

## Gereksinimler

- Geometry Dash 2.2091
- Geode 6.1.0+

## Derleme

```sh
git clone https://github.com/egemenkavuk2-cloud/dash-learner.git
cd dash-learner
export GEODE_SDK=/path/to/geode-sdk
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

CI (GitHub Actions) Windows, macOS, Android32 ve Android64 hedefleri icin otomatik
olarak derler.

## Kullanim

1. Modu Geode ile yukle.
2. Ayarlar > Dash Learner > **Bot enabled** secenegini ac.
3. **Training speed** ile oyun hizini 1x-4x arasinda ayarla (bot egitim icin hizli oynar).
4. **Forget everything on next start** ile ogrenme tablosunu sifirlayabilirsin.

## Bilinen sinirlar

Yalnizca cube, ship ve ufo modlarini destekler. Tehlike olarak yalnizca spike ve saw
nesnelerini tanir. Blok, orb, pad, ball, wave, robot, spider ve swing modlarini yok sayar.
Gercek bir level-beater degil, temel bir bot.
