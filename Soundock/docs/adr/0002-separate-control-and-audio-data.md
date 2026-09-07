# ADR-0002: 制御面と音声データ面を分離する

- Status: Accepted
- Date: 2026-09-02

## Context

Soundock.appとcoreaudiod内のdriverは、接続状態と共有memory handleを交換しながら、各audio callbackで
48 kHz stereo sampleを渡す必要があります。音声sampleをXPC messageとして毎周期送る方式は、
allocation、serialization、scheduler待ち、priority inversionをrealtime pathへ持ち込みます。

## Decision

- 接続、認証、状態、generation、共有memory handleはXPC/Mach control helperで交換します。
- 音声sampleは共有memory上のSPSC ring bufferで渡します。
- callbackは事前確保memory、atomic、bounded copy/mixだけを使用します。
- app、driver、helperの再接続ではgenerationを更新し、古いmappingの音声を再利用しません。
- mapping revokeではcallback gateを閉じ、active callbackをdrainしてからunmapします。

## Consequences

- realtime callbackはIPC応答を待たず、consumer不在時もdropまたはzero-fillで継続できます。
- ring ABI、control protocol、generationの互換性管理が必要です。
- helperは接続順、切断、mapping配布を直列化しなければなりません。
- `driver-ready`はmapping公開までしか保証せず、音声到達は別の実録音または観測で確認します。
