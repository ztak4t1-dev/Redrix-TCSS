# Redrix-TCSS

Google Redrix の USB-C ポート制御ドライバーと Intel PMC MUX 用 INF のソースです。v0.1.3 はソース版のプレリリースです。対象は Google Redrix、BIOS `MrChromebox-2609.3`、Windows 11 x64 ビルド 26100 以降です。

| 場所 | バージョン | 役割 |
| --- | --- | --- |
| [Base/](Base/) | 0.1.2.0 | `INTC1026` を通じたポート切り替えと、`INTC1079` からの状態読み取り。 |
| [Mux/](Mux/) | 0.1.3.0 | `INTC105C` を Windows に登録する INF。物理ポートは親の TCSS ドライバーが制御します。 |
| [Base/tests/](Base/tests/) | | EC・PMC の通信と BIOS 情報の再試行に対するホスト側テスト。 |

## 実機で確認したこと

Google Redrix 1 台で、MUX 登録後に `INTC105C` の問題コードが 28 から 0 に変わりました。Philips 439P9H の USB-C 接続を切断した後、再接続した画面を Windows がアクティブなディスプレイとして再認識しました。

## ビルドと配布について

親ドライバーのビルド手順は [Base/build.ps1](Base/build.ps1)、カタログ作成と開発用署名は [Base/stage.ps1](Base/stage.ps1) と [Mux/BuildMux.ps1](Mux/BuildMux.ps1) にあります。ビルドには別途、適切にライセンスされた Microsoft C++ ツール、Windows SDK、Windows Driver Kit が必要です。テストには [Base/tests/run.ps1](Base/tests/run.ps1) と [Base/tests/run-bios-tests.ps1](Base/tests/run-bios-tests.ps1) を使います。

GitHub の **Source code (zip)** は開発用ソースです。インストーラーやビルド済みの `.sys` の配布は保留しています。ルートの `01-Install.cmd` と `Setup.ps1` は元の配布キット用で、同梱を想定した署名済みパッケージと固定ハッシュを参照します。ソースを展開しただけの状態ではインストールできません。

## 上流プロジェクト

MIT の `crosec-tcss`、ChromiumOS EC の通信仕様、CoolStar の EC バスインターフェースなどの出典、著作権表示、ライセンスは [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt) に記載しています。
