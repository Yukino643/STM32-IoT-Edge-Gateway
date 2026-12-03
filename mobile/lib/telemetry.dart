import 'dart:convert';

import 'package:http/http.dart' as http;

const historyLimit = 30;
const sampleTimeout = Duration(seconds: 20);

enum Rs485Status { ok, waiting, timeout, stale, error }

class Rs485Sample {
  const Rs485Sample({
    required this.station,
    required this.status,
    required this.reportTime,
    this.raw,
    this.sampleTime,
  });

  factory Rs485Sample.fromJson(Map<String, dynamic> json) {
    final station = json['station'];
    final raw = json['raw'];
    final reportTime = _parseTime(json['time']);
    final sampleTime = _parseTime(json['sampled_at']);
    final status = switch (json['status']) {
      'ok' => Rs485Status.ok,
      'waiting' => Rs485Status.waiting,
      'timeout' => Rs485Status.timeout,
      'stale' => Rs485Status.stale,
      'error' => Rs485Status.error,
      _ => null,
    };
    if (station is! int ||
        station < 1 ||
        station > 247 ||
        status == null ||
        reportTime == null ||
        (status == Rs485Status.ok &&
            (raw is! int ||
                raw < 0 ||
                raw > 65535 ||
                sampleTime == null ||
                sampleTime.isAfter(reportTime)))) {
      throw const FormatException('无效的 RS485 样本');
    }
    return Rs485Sample(
      station: station,
      status: status,
      reportTime: reportTime,
      raw: status == Rs485Status.ok ? raw as int : null,
      sampleTime: status == Rs485Status.ok ? sampleTime : null,
    );
  }

  final int station;
  final Rs485Status status;
  final DateTime reportTime;
  final int? raw;
  final DateTime? sampleTime;

  static DateTime? _parseTime(Object? value) =>
      value is String ? DateTime.tryParse(value) : null;

  bool isExpiredAt(DateTime now) =>
      now.difference(sampleTime ?? reportTime) >= sampleTimeout;
}

class EnvironmentSample {
  const EnvironmentSample({
    required this.time,
    required this.temperature,
    required this.humidity,
    this.pressureHpa,
    this.cached = false,
    this.updatedMetrics,
  });

  factory EnvironmentSample.fromJson(Map<String, dynamic> json) {
    final rawTime =
        json['time'] ?? json['at'] ?? json['timestamp'] ?? json['update_at'];
    final time = switch (rawTime) {
      String value => DateTime.tryParse(value),
      int value when value >= 0 && value <= 8640000000000000 =>
        DateTime.fromMillisecondsSinceEpoch(value, isUtc: true),
      _ => null,
    };
    if (time == null) throw const FormatException('无效的样本时间');
    final temperature = _readNumber(
      json['temperature'],
      'temperature',
      -273.15,
      500,
    );
    final humidity = _readNumber(json['humidity'], 'humidity', 0, 100);
    final pressure = _readNumber(json['pressure_hpa'], 'pressure_hpa', 1, 2000);
    if (temperature == null && humidity == null && pressure == null) {
      throw const FormatException('样本没有可用的环境读数');
    }
    final updated = json['updated'];
    return EnvironmentSample(
      time: time,
      temperature: temperature,
      humidity: humidity,
      pressureHpa: pressure,
      updatedMetrics: updated is List
          ? Set.unmodifiable(updated.whereType<String>())
          : null,
      cached: switch (json['cached']) {
        true => true,
        String flag => const {'true', '1'}.contains(flag.trim().toLowerCase()),
        _ => false,
      },
    );
  }

  final DateTime time;
  final double? temperature;
  final double? humidity;
  final double? pressureHpa;
  final bool cached;
  final Set<String>? updatedMetrics;

  bool isExpiredAt(DateTime now) => now.difference(time) >= sampleTimeout;

  static double? _readNumber(
    Object? node,
    String field,
    double min,
    double max,
  ) {
    if (node == null) return null;
    final raw = node is Map<String, dynamic> ? node['value'] : node;
    final value = switch (raw) {
      num number => number.toDouble(),
      String number => double.tryParse(number),
      _ => null,
    };
    if (value == null || !value.isFinite || value < min || value > max) {
      throw FormatException('无效的样本字段 $field');
    }
    return value;
  }
}

typedef FirmwareSnapshot = ({
  int? version,
  DateTime? upgradedAt,
  List<FirmwareJob> history,
});

typedef FirmwareJob = ({
  int version,
  String? slot,
  String status,
  DateTime updatedAt,
});

class TelemetryClient {
  TelemetryClient(this.baseUrl, this._client);

  final String baseUrl;
  final http.Client _client;

  Future<void> checkHealth() async {
    await _get(['health']);
  }

  Future<FirmwareSnapshot> fetchFirmware() async {
    final root = await _get(['api', 'ota', 'device'], query: {'history': '1'});
    final data = root?['data'];
    if (data case {'device': final device, 'history': List<dynamic> history}) {
      int? version;
      DateTime? upgradedAt;
      if (device != null) {
        if (device case {
          'version': int number,
          'upgraded_at': final updated,
        } when number > 0 && (updated == null || updated is String)) {
          version = number;
          upgradedAt = updated == null
              ? null
              : DateTime.parse(updated as String);
        } else {
          throw const FormatException('无效的固件版本信息');
        }
      }
      return (
        version: version,
        upgradedAt: upgradedAt,
        history: history.map(_firmwareJob).toList(),
      );
    }
    throw const FormatException('无效的固件版本信息');
  }

  static FirmwareJob _firmwareJob(Object? data) {
    if (data case {
      'version': int version,
      'slot': final slot,
      'status': String status,
      'updated_at': String updatedAt,
    } when version > 0 && (slot == null || slot == 'A' || slot == 'B')) {
      return (
        version: version,
        slot: slot as String?,
        status: status,
        updatedAt: DateTime.parse(updatedAt),
      );
    }
    throw const FormatException('无效的升级记录');
  }

  Future<EnvironmentSample?> fetchLatest() async {
    final root = await _get(['api', 'sensor', 'latest'], allowEmpty: true);
    if (root == null) return null;
    return _parseSample(root['data']);
  }

  Future<Rs485Sample?> fetchRs485() async {
    final root = await _get(
      ['api', 'sensor', 'latest'],
      query: {'source': 'rs485'},
      allowEmpty: true,
    );
    final data = root?['data'];
    // Earlier gateway releases ignore the source query.
    if (root == null ||
        (data is Map<String, dynamic> && !data.containsKey('station'))) {
      return null;
    }
    if (data is! Map<String, dynamic>) {
      throw const FormatException('无效的 RS485 响应');
    }
    return Rs485Sample.fromJson(data);
  }

  Future<List<EnvironmentSample>> fetchHistory() async {
    final root = await _get(
      ['api', 'sensor', 'history'],
      query: {'limit': '$historyLimit'},
      allowEmpty: true,
    );
    if (root == null) return [];
    final data = root['data'];
    if (data is! List<dynamic>) throw const FormatException('无效的历史数据');
    return data.map(_parseSample).toList();
  }

  static EnvironmentSample _parseSample(Object? data) {
    if (data is! Map<String, dynamic>) {
      throw const FormatException('无效的环境样本');
    }
    return EnvironmentSample.fromJson(data);
  }

  Future<Map<String, dynamic>?> _get(
    List<String> path, {
    Map<String, String>? query,
    bool allowEmpty = false,
  }) async {
    final base = Uri.tryParse(baseUrl);
    if (base == null ||
        base.scheme != 'https' ||
        base.host.isEmpty ||
        base.userInfo.isNotEmpty ||
        base.hasQuery ||
        base.hasFragment ||
        (base.path.isNotEmpty && base.path != '/')) {
      throw const FormatException('服务地址须为 HTTPS 域名或主机地址');
    }
    final response = await _client
        .get(
          base.replace(pathSegments: path, queryParameters: query),
          headers: const {'Accept': 'application/json'},
        )
        .timeout(const Duration(seconds: 5));
    if (allowEmpty && response.statusCode == 204) return null;
    if (response.statusCode != 200) {
      throw TelemetryException('服务器返回 HTTP ${response.statusCode}');
    }
    final root = jsonDecode(utf8.decode(response.bodyBytes));
    if (root is! Map<String, dynamic>) {
      throw const FormatException('响应不是 JSON 对象');
    }
    final code = root['code'];
    if (allowEmpty && code == 'NO_DATA') return null;
    if (root['ok'] == false ||
        (code != null && code != 0 && code != '0' && code != '')) {
      throw const TelemetryException('服务器未能提供环境数据');
    }
    return root;
  }

  void close() => _client.close();
}

class TelemetryException implements Exception {
  const TelemetryException(this.message);

  final String message;

  @override
  String toString() => message;
}
