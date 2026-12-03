import 'dart:async';
import 'dart:convert';

import 'package:edge_gateway_app/main.dart';
import 'package:edge_gateway_app/telemetry.dart';
import 'package:fl_chart/fl_chart.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:http/http.dart' as http;
import 'package:http/testing.dart';

Map<String, Object> sample(DateTime time) => {
  'temperature': 24.7,
  'humidity': 53.6,
  'pressure_hpa': 1008.4,
  'time': time.toUtc().toIso8601String(),
  'cached': false,
};

http.Response response(Map<String, Object> payload, [int status = 200]) =>
    http.Response(
      jsonEncode(payload),
      status,
      headers: {'content-type': 'application/json; charset=utf-8'},
    );

void main() {
  for (final size in [const Size(360, 800), const Size(390, 844)]) {
    testWidgets('demo has three equal cards at ${size.width}', (tester) async {
      await tester.binding.setSurfaceSize(size);
      addTearDown(() => tester.binding.setSurfaceSize(null));
      await tester.pumpWidget(const GatewayApp());
      expect(find.text('演示数据'), findsOneWidget);
      expect(find.text('最后更新时间'), findsOneWidget);
      expect(find.text('数据新鲜度'), findsOneWidget);
      final icons = [
        Icons.thermostat_rounded,
        Icons.water_drop_rounded,
        Icons.speed_rounded,
      ].map((icon) => tester.getTopLeft(find.byIcon(icon))).toList();
      expect(icons.map((offset) => offset.dy).toSet(), hasLength(1));
      expect(
        icons[1].dx - icons[0].dx,
        closeTo(icons[2].dx - icons[1].dx, 0.01),
      );
      expect(find.text('1008.4'), findsOneWidget);
      expect(find.textContaining('蓝牙'), findsNothing);
      final pressure = find.descendant(
        of: find.byWidgetPredicate((widget) => widget is SegmentedButton),
        matching: find.text('气压'),
      );
      await tester.ensureVisible(pressure);
      await tester.tap(pressure);
      await tester.pumpAndSettle();
      final chart = tester.widget<LineChart>(find.byType(LineChart));
      expect(chart.data.lineBarsData.single.spots.last.y, 1008.4);
      expect(tester.takeException(), isNull);
    });
  }

  testWidgets(
    'live card differentiates connecting, empty, repeat and offline',
    (tester) async {
      final first = Completer<http.Response>();
      final now = DateTime.now();
      var requestCount = 0;
      var offline = false;
      final client = TelemetryClient(
        'https://example.test',
        MockClient((request) async {
          expect(request.url.queryParameters['source'], isNot('rs485'));
          if (request.url.path == '/api/sensor/history') {
            expect(request.url.queryParameters['limit'], '30');
            return response({
              'ok': true,
              'data': [sample(now.subtract(const Duration(seconds: 2)))],
            });
          }
          expect(request.url.path, '/api/sensor/latest');
          requestCount++;
          if (requestCount == 1) return first.future;
          if (offline) throw http.ClientException('offline');
          return response({'code': 0, 'data': sample(now)});
        }),
      );
      await tester.pumpWidget(GatewayApp(client: client));
      expect(find.text('正在连接'), findsOneWidget);
      expect(find.text('尚无样本'), findsOneWidget);
      first.complete(response({'ok': false, 'code': 'NO_DATA'}));
      await tester.pumpAndSettle();
      expect(find.text('服务器已连接'), findsOneWidget);
      expect(find.text('等待网关上报'), findsOneWidget);

      await tester.pump(const Duration(seconds: 2));
      await tester.pumpAndSettle();
      expect(find.text('有新样本'), findsOneWidget);
      expect(find.text('RS485 测点'), findsNothing);
      await tester.pump(const Duration(seconds: 2));
      await tester.pumpAndSettle();
      expect(find.text('暂无新样本'), findsOneWidget);

      offline = true;
      await tester.pump(const Duration(seconds: 2));
      await tester.pumpAndSettle();
      expect(find.text('连接异常'), findsOneWidget);
      expect(find.text('1008.4'), findsOneWidget);
      await tester.pumpWidget(const SizedBox());
    },
  );

  testWidgets('stale sample stays separate from server connection', (
    tester,
  ) async {
    final old = sample(DateTime.now().subtract(const Duration(minutes: 1)));
    final client = TelemetryClient(
      'https://example.test',
      MockClient((request) async {
        return response({
          'ok': true,
          'data': request.url.path.endsWith('/history') ? <Object>[old] : old,
        });
      }),
    );
    await tester.pumpWidget(GatewayApp(client: client));
    await tester.pumpAndSettle();
    expect(find.text('服务器已连接'), findsOneWidget);
    expect(find.text('样本已过期'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets(
    'OTA page updates the confirmed version and shows newest jobs first',
    (tester) async {
      await tester.binding.setSurfaceSize(const Size(360, 800));
      addTearDown(() => tester.binding.setSurfaceSize(null));
      var version = 15;
      final now = DateTime.now();
      final client = TelemetryClient(
        'https://example.test',
        MockClient((request) async {
          if (request.url.path == '/api/ota/device') {
            expect(request.url.queryParameters, {'history': '1'});
            return response({
              'ok': true,
              'data': {
                'device': {
                  'version': version,
                  'upgraded_at': version == 16 ? now.toIso8601String() : null,
                },
                'history': [
                  if (version == 16)
                    {
                      'version': 16,
                      'slot': 'B',
                      'status': 'succeeded',
                      'updated_at': now.toIso8601String(),
                    },
                  if (version == 16)
                    {
                      'version': 15,
                      'slot': 'A',
                      'status': 'failed',
                      'updated_at': now
                          .subtract(const Duration(days: 1))
                          .toIso8601String(),
                    },
                ],
              },
            });
          }
          return response({
            'ok': true,
            'data': request.url.path.endsWith('/history') ? [] : sample(now),
          });
        }),
      );
      await tester.pumpWidget(GatewayApp(client: client));
      await tester.pumpAndSettle();
      await tester.tap(find.byTooltip('OTA 固件版本'));
      await tester.pumpAndSettle();
      expect(find.text('v15'), findsOneWidget);
      expect(find.text('暂无升级记录'), findsOneWidget);

      version = 16;
      await tester.pump(const Duration(seconds: 5));
      await tester.pumpAndSettle();
      expect(find.text('v16'), findsOneWidget);
      expect(find.text('暂无升级记录'), findsNothing);
      expect(
        tester.getTopLeft(find.text('v16 · 升级成功')).dy,
        lessThan(tester.getTopLeft(find.text('v15 · 升级失败')).dy),
      );
      final time = now
          .toIso8601String()
          .substring(0, 19)
          .replaceFirst('T', ' ');
      expect(find.text('B 槽 · 完成时间 $time'), findsOneWidget);
      expect(find.textContaining('A 槽 · 更新时间'), findsOneWidget);
      await tester.pumpWidget(const SizedBox());
    },
  );

  test('accepts legacy point formats and rejects incorrect pressure units', () {
    final data = {
      'temperature': {'value': '24.7'},
      'humidity': '53.6',
      'timestamp': DateTime.now().millisecondsSinceEpoch,
    };
    expect(EnvironmentSample.fromJson(data).pressureHpa, isNull);
    expect(
      () => EnvironmentSample.fromJson({...data, 'pressure_hpa': 100840}),
      throwsFormatException,
    );
  });

  testWidgets('single-metric samples keep missing cards visible', (
    tester,
  ) async {
    final now = DateTime.now();
    var latest = <String, Object>{
      'time': now.toUtc().toIso8601String(),
      'pressure_hpa': 1007.6,
      'updated': ['pressure_hpa'],
    };
    final client = TelemetryClient(
      'https://example.test',
      MockClient(
        (request) async => response({
          'ok': true,
          'data': request.url.path.endsWith('/history') ? [latest] : latest,
        }),
      ),
    );
    await tester.pumpWidget(GatewayApp(client: client));
    await tester.pumpAndSettle();
    expect(find.text('1007.6'), findsOneWidget);
    expect(find.text('--'), findsNWidgets(2));

    latest = {
      ...latest,
      'time': now.add(const Duration(seconds: 1)).toUtc().toIso8601String(),
      'temperature': 27.8,
      'updated': ['temperature'],
    };
    await tester.pump(const Duration(seconds: 2));
    await tester.pumpAndSettle();
    expect(find.text('27.8'), findsOneWidget);
    expect(find.text('1007.6'), findsOneWidget);
    expect(find.text('--'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });
}
