import 'dart:async';
import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/material.dart';
import 'package:http/http.dart' as http;

import '../telemetry.dart';
import '../widgets/dashboard.dart';
import 'firmware_page.dart';

class HomePage extends StatefulWidget {
  const HomePage({super.key, this.client});

  final TelemetryClient? client;

  @override
  State<HomePage> createState() => _HomePageState();
}

class _HomePageState extends State<HomePage> with WidgetsBindingObserver {
  Timer? _pollTimer;
  EnvironmentSample? _sample;
  List<EnvironmentSample> _history = [];
  Future<void>? _pending;
  String? _issue;
  bool _reachable = false;
  bool _hasResult = false;
  bool _hasNewSample = false;
  bool _awaitingSample = true;
  bool _historyLoaded = false;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    if (widget.client == null) {
      _loadDemo();
    } else {
      _startPolling();
    }
  }

  void _loadDemo() {
    final now = DateTime.now();
    _history = [
      for (var index = 0; index < 24; index++)
        EnvironmentSample(
          time: now.subtract(Duration(seconds: (23 - index) * 2)),
          temperature: 24.7 + 0.9 * math.sin((index - 23) / 4),
          humidity: 53.6 + 2.2 * math.sin((index - 23) / 5),
          pressureHpa: 1008.4 + 0.8 * math.sin((index - 23) / 6),
        ),
    ];
    _sample = _history.last;
  }

  void _startPolling() {
    _pollTimer?.cancel();
    unawaited(_refresh());
    _pollTimer = Timer.periodic(
      const Duration(seconds: 2),
      (_) => unawaited(_refresh()),
    );
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (widget.client == null) return;
    if (state == AppLifecycleState.resumed) {
      _startPolling();
    } else {
      _pollTimer?.cancel();
    }
  }

  Future<void> _refresh() {
    final client = widget.client;
    if (client == null) {
      setState(_loadDemo);
      return Future.value();
    }
    return _pending ??= _fetch(client).whenComplete(() => _pending = null);
  }

  Future<void> _fetch(TelemetryClient client) async {
    try {
      final latest = await client.fetchLatest();
      if (!mounted) return;
      setState(() {
        _hasResult = true;
        _reachable = true;
        _issue = null;
        _awaitingSample = latest == null;
        final previous = _sample;
        _hasNewSample =
            latest != null &&
            !latest.cached &&
            !latest.isExpiredAt(DateTime.now()) &&
            (previous == null || latest.time.isAfter(previous.time));
        if (latest != null &&
            (previous == null || !latest.time.isBefore(previous.time))) {
          _sample = latest;
          _mergeHistory([latest]);
        }
      });
    } on FormatException catch (error) {
      var reachable = false;
      try {
        await client.checkHealth();
        reachable = true;
      } on Exception catch (healthError) {
        debugPrint('网关健康检查失败：$healthError');
      }
      _markIssue(error.message, reachable: reachable);
      return;
    } on TelemetryException catch (error) {
      _markIssue(error.message, reachable: true);
      return;
    } on TimeoutException {
      _markIssue('服务器响应超时', reachable: false);
      return;
    } on http.ClientException {
      _markIssue('无法连接服务器', reachable: false);
      return;
    } on IOException {
      _markIssue('网络连接不可用', reachable: false);
      return;
    }

    if (_historyLoaded || _sample == null) return;
    try {
      final history = await client.fetchHistory();
      if (!mounted) return;
      setState(() => _mergeHistory(history));
      _historyLoaded = true;
    } on Exception catch (error) {
      // 当前读数仍有效。历史入口失败后保留本机已收集的样本。
      debugPrint('环境历史请求失败：$error');
      _historyLoaded = true;
    }
  }

  void _markIssue(String issue, {required bool reachable}) {
    if (!mounted) return;
    setState(() {
      _hasResult = true;
      _reachable = reachable;
      _hasNewSample = false;
      _issue = issue;
    });
  }

  void _mergeHistory(List<EnvironmentSample> incoming) {
    final byTime = <int, EnvironmentSample>{
      for (final sample in incoming) sample.time.microsecondsSinceEpoch: sample,
      for (final sample in _history) sample.time.microsecondsSinceEpoch: sample,
    };
    if (_sample case final latest?) {
      byTime[latest.time.microsecondsSinceEpoch] = latest;
    }
    final points = byTime.values.toList()
      ..sort((a, b) => a.time.compareTo(b.time));
    _history = points.length <= historyLimit
        ? points
        : points.sublist(points.length - historyLimit);
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _pollTimer?.cancel();
    widget.client?.close();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final demo = widget.client == null;
    final sample = _sample;
    final now = DateTime.now();
    final expired = !demo && (sample?.isExpiredAt(now) ?? false);
    final state = switch ((_hasResult, _reachable, _issue, expired)) {
      _ when demo => LinkState.demo,
      (false, _, _, _) => LinkState.connecting,
      (_, false, _, _) => LinkState.unreachable,
      (_, _, String(), _) => LinkState.error,
      (_, _, _, true) => LinkState.stale,
      _ when _awaitingSample => LinkState.waiting,
      _ => LinkState.connected,
    };
    final freshness = switch (sample) {
      null => '尚无样本',
      _ when demo => '模拟样本',
      _ when expired => '样本已过期',
      _ when sample.cached => '服务器缓存',
      _ when _hasNewSample => '有新样本',
      _ => '暂无新样本',
    };

    return Scaffold(
      appBar: AppBar(
        title: const Text('工业边缘网关'),
        actions: [
          if (widget.client case final client?)
            IconButton(
              tooltip: 'OTA 固件版本',
              onPressed: () => Navigator.of(context).push(
                MaterialPageRoute<void>(
                  builder: (_) => FirmwarePage(client: client),
                ),
              ),
              icon: const Icon(Icons.system_update_alt_rounded),
            ),
          IconButton(
            tooltip: '刷新数据',
            onPressed: _refresh,
            icon: const Icon(Icons.refresh_rounded),
          ),
          const SizedBox(width: 8),
        ],
      ),
      body: SafeArea(
        top: false,
        child: RefreshIndicator(
          onRefresh: _refresh,
          child: ListView(
            physics: const AlwaysScrollableScrollPhysics(),
            padding: const EdgeInsets.fromLTRB(18, 16, 18, 24),
            children: [
              Center(
                child: ConstrainedBox(
                  constraints: const BoxConstraints(maxWidth: 640),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      MainStatusCard(
                        state: state,
                        issue: _issue,
                        sampleTime: sample?.time,
                        freshness: freshness,
                      ),
                      const SizedBox(height: 24),
                      const _SectionTitle('当前环境数据'),
                      const SizedBox(height: 12),
                      CurrentMetricsCard(sample: sample),
                      const SizedBox(height: 24),
                      const _SectionTitle('环境趋势'),
                      const SizedBox(height: 12),
                      HistoryChartCard(history: _history),
                    ],
                  ),
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _SectionTitle extends StatelessWidget {
  const _SectionTitle(this.label);

  final String label;

  @override
  Widget build(BuildContext context) => Text(
    label,
    style: const TextStyle(
      color: Color(0xFF182820),
      fontSize: 18,
      fontWeight: FontWeight.w700,
    ),
  );
}
