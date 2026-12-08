# dash-learner

Geometry Dash icin (Geode mod) kendi ogrenen bir bot. Ogrenme tablosu yavas yavas
gelisir: her olumde hatanin bedeli yazilir, her basarida o karar deger kazanir.

## Durum

- Desteklenen oyun modlari (9/9): **cube, ship, ufo, ball, wave, robot, spider, swing**
- Algilanan nesneler: **spike / saw**, **blok / egim**, **zincir (jump orb)**,
  **pembe zincir (flip orb)**, **gravity zinciri**, **pad**
- Portal gecisleri (ufo/ship/ball/wave/robot/spider/swing, gravity, mirror) oyunda
  otomatik olarak gerceklesir ve botun durumu buna gore guncellenir

## Ogrenme nasil calisiyor

1. **Algilama:** Leveldaki tum nesneler siniflandirilir ve x sirasiyla tutulur.
2. **Durum:** Bot onundeki nesneye bakip durumu
   `(oyun modu, nesne tipi, yercekimi, mesafe kovasi, yukseklik kovasi)` olarak yazar.
3. **Tablo:** Her durum icin "yap" ve "bekle" degerleri tutulur. Bu bir **zamanlama**
   politikasidir: buton tam ne zaman kullanilacak?
4. **Refleks:** Duruma bakan refleks katmani **ne** yapilacagini belirler:
   `tap` (zipma / flip) veya `hold` (ucus / dash / hiz).
5. **Odul:** Bot takip ettigi nesneyi gecerse `+1`, yanina olurse `-1` alir.
   Zincir ve padler yalnizca **kullanildiginda** odul alir, atlanmasi cezalandirilmaz.
6. **Refleks yedegi:** Henuz hic ogrenilmemis durumlarda makul bir refleks zamanlamasi
   kullanilir; bot ilk oyundan itibaren oynayabilir, sonra kendini gelistirir.

Tablodaki degerler mesafeye gore normalize edildigi icin bir seviyede ogrenilenler
baska seviyelerde de gecerlidir. Tablo `qtable2.bin` olarak kaydedilir ve oyunlar
arasinda tasinir.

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
3. **Training speed** ile oyun hizini 1x-4x arasinda ayarla: bot egitim icin hizli
   oynar, daha cok deneme daha cok ogrenme demektir.
4. **Exploration** degeri ile deneme/onay dengesini ayarla:
   - `0.00-0.05` -> bot ogrenmis en iyi cizgiyi oynar (hizli seviye gecisi icin)
   - `0.15-0.30` -> daha cok yeni sey deneyerek daha hizli ogrenir
5. **Forget everything on next start** ile ogrenme tablosunu sifirlayabilirsin.

## Ipuclari

- Tablo dosyasi modun kayit klasorunde `qtable2.bin` olarak durur. Ayni tabloyla
  baska bir bilgisayarda devam etmek icin bu dosyayi kopyalayabilirsin.
- Bot oldukce uzun sure cogunlukla olur; bu normaldir, ogrenme bu sekilde isler.
- Ilk denemelerde **Training speed** 3x-4x yapmak, tablonun hizla dolmasini saglar.
- Tabloyu sifirlamak istiyorsan `qtable2.bin` dosyasini silmen de yeterli.

## Bilinen sinirlar

Refleks zamanlamalari kaba yaklasimdir. Bloklarin uzerine ziplama, egimler,
gravity flip zincirleri ve mirror portal gibi durumlar tam olarak modellenmez;
ogrenme tablosu bunlari zamanla iyilestirir ama kusursuz degildir.
