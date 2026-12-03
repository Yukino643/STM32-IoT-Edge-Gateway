import 'dart:math' as math;

import 'package:fl_chart/fl_chart.dart';
import 'package:flutter/material.dart';

import '../telemetry.dart';

enum LinkState {
  demo,
  connecting,
  connected,
  waiting,
  stale,
  unreachable,
  error,
}

class MainStatusCard extends StatelessWidget {
  const MainStatusCard({
    super.key,
    required this.state,
    required this.freshness,
    this.issue,
    this.sampleTime,
  });

  final LinkState state;
  final String freshness;
  final String? issue;
  final DateTime? sampleTime;

  @override
  Widget build(BuildContext context) {
    final (title, message, icon, start, end) = switch (state) {
      LinkState.demo => (
        '演示数据',
        '模拟环境样本',
        Icons.router_rounded,
        const Color(0xFF26725F),
        const Color(0xFF15473D),
      ),
      LinkState.connecting => (
        '正在连接',
        '正在连接网关服务器…',
        Icons.sync_rounded,
        const Color(0xFF34798C),
        const Color(0xFF204F60),
      ),
      LinkState.connected => (
        '服务器已连接',
        '网关数据接收正常',
        Icons.cloud_done_rounded,
        const Color(0xFF26725F),
        const Color(0xFF15473D),
      ),
      LinkState.waiting => (
        '服务器已连接',
        '等待网关上报',
        Icons.hourglass_empty_rounded,
        const Color(0xFF34798C),
        const Color(0xFF204F60),
      ),
      LinkState.stale => (
        '服务器已连接',
        '网关上报已过期',
        Icons.schedule_rounded,
        const Color(0xFF8A5D29),
        const Color(0xFF65431E),
      ),
      LinkState.unreachable => (
        '连接异常',
        '无法连接网关服务器',
        Icons.cloud_off_rounded,
        const Color(0xFF5C6571),
        const Color(0xFF34404A),
      ),
      LinkState.error => (
        '服务器响应异常',
        '暂时无法读取样本',
        Icons.error_outline_rounded,
        const Color(0xFF8A5D29),
        const Color(0xFF65431E),
      ),
    };

    return Container(
      padding: const EdgeInsets.all(22),
      decoration: BoxDecoration(
        gradient: LinearGradient(
          colors: [start, end],
          begin: Alignment.topLeft,
          end: Alignment.bottomRight,
        ),
        borderRadius: BorderRadius.circular(30),
        boxShadow: const [
          BoxShadow(
            color: Color(0x16243E36),
            blurRadius: 20,
            offset: Offset(0, 12),
          ),
        ],
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              CircleAvatar(
                radius: 24,
                backgroundColor: Colors.white.withValues(alpha: 0.22),
                child: Icon(icon, color: Colors.white),
              ),
              const SizedBox(width: 14),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      title,
                      style: const TextStyle(
                        color: Colors.white,
                        fontSize: 22,
                        fontWeight: FontWeight.w700,
                      ),
                    ),
                    const SizedBox(height: 4),
                    Text(
                      issue ?? message,
                      style: const TextStyle(color: Color(0xFFF2F7F6)),
                    ),
                  ],
                ),
              ),
            ],
          ),
          const SizedBox(height: 18),
          Wrap(
            spacing: 16,
            runSpacing: 10,
            children: [
              _StatusTile(
                label: '最后更新时间',
                value: switch (sampleTime) {
                  final time? => _clock(time),
                  null => '--',
                },
              ),
              _StatusTile(label: '数据新鲜度', value: freshness),
            ],
          ),
        ],
      ),
    );
  }
}

class _StatusTile extends StatelessWidget {
  const _StatusTile({required this.label, required this.value});

  final String label;
  final String value;

  @override
  Widget build(BuildContext context) => Container(
    padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
    decoration: BoxDecoration(
      color: Colors.white.withValues(alpha: 0.15),
      borderRadius: BorderRadius.circular(18),
      border: Border.all(color: Colors.white.withValues(alpha: 0.16)),
    ),
    child: Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Text(
          label,
          style: const TextStyle(
            color: Color(0xFFE1EFEB),
            fontSize: 12,
            fontWeight: FontWeight.w600,
          ),
        ),
        const SizedBox(height: 6),
        Text(
          value,
          style: const TextStyle(
            color: Colors.white,
            fontSize: 15,
            fontWeight: FontWeight.w700,
            fontFeatures: [FontFeature.tabularFigures()],
          ),
        ),
      ],
    ),
  );
}

enum _Metric {
  temperature(
    '温度',
    '°C',
    Icons.thermostat_rounded,
    Color(0xFF994522),
    Color(0xFFFBEDE4),
  ),
  humidity(
    '湿度',
    '%RH',
    Icons.water_drop_rounded,
    Color(0xFF245D89),
    Color(0xFFE7F1FA),
  ),
  pressure(
    '气压',
    'hPa',
    Icons.speed_rounded,
    Color(0xFF1C6554),
    Color(0xFFE2F1E9),
  );

  const _Metric(this.label, this.unit, this.icon, this.accent, this.surface);

  final String label;
  final String unit;
  final IconData icon;
  final Color accent;
  final Color surface;

  double? value(EnvironmentSample? sample) => switch (this) {
    temperature => sample?.temperature,
    humidity => sample?.humidity,
    pressure => sample?.pressureHpa,
  };

  bool wasUpdated(EnvironmentSample sample) =>
      sample.updatedMetrics?.contains(
        this == pressure ? 'pressure_hpa' : name,
      ) ??
      true;
}

class CurrentMetricsCard extends StatelessWidget {
  const CurrentMetricsCard({super.key, required this.sample});

  final EnvironmentSample? sample;

  @override
  Widget build(BuildContext context) => Row(
    children: [
      for (final (index, metric) in _Metric.values.indexed) ...[
        if (index > 0) const SizedBox(width: 8),
        Expanded(
          child: _MetricTile(metric: metric, value: metric.value(sample)),
        ),
      ],
    ],
  );
}

class _MetricTile extends StatelessWidget {
  const _MetricTile({required this.metric, required this.value});

  final _Metric metric;
  final double? value;

  @override
  Widget build(BuildContext context) {
    final number = value?.toStringAsFixed(1) ?? '--';
    return Semantics(
      label:
          '${metric.label} ${value == null ? "暂无数据" : "$number ${metric.unit}"}',
      excludeSemantics: true,
      child: DecoratedBox(
        decoration: BoxDecoration(
          color: metric.surface,
          borderRadius: BorderRadius.circular(12),
        ),
        child: Padding(
          padding: const EdgeInsets.all(10),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Icon(metric.icon, color: metric.accent, size: 22),
              const SizedBox(height: 10),
              Text(
                metric.label,
                style: TextStyle(
                  color: metric.accent,
                  fontWeight: FontWeight.w700,
                  fontSize: 14,
                ),
              ),
              const SizedBox(height: 6),
              SizedBox(
                height: 32,
                width: double.infinity,
                child: FittedBox(
                  fit: BoxFit.scaleDown,
                  alignment: Alignment.centerLeft,
                  child: Text(
                    number,
                    style: const TextStyle(
                      color: Color(0xFF182820),
                      fontWeight: FontWeight.w700,
                      fontSize: 24,
                      fontFeatures: [FontFeature.tabularFigures()],
                    ),
                  ),
                ),
              ),
              Text(
                metric.unit,
                style: TextStyle(
                  color: metric.accent,
                  fontWeight: FontWeight.w600,
                  fontSize: 12,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class HistoryChartCard extends StatefulWidget {
  const HistoryChartCard({super.key, required this.history});

  final List<EnvironmentSample> history;

  @override
  State<HistoryChartCard> createState() => _HistoryChartCardState();
}

class _HistoryChartCardState extends State<HistoryChartCard> {
  _Metric _metric = _Metric.temperature;

  @override
  Widget build(BuildContext context) => DecoratedBox(
    decoration: BoxDecoration(
      color: Colors.white,
      border: Border.all(color: const Color(0xFFD7E1DB)),
      borderRadius: BorderRadius.circular(12),
    ),
    child: Padding(
      padding: const EdgeInsets.all(12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          SegmentedButton<_Metric>(
            showSelectedIcon: false,
            segments: [
              for (final metric in _Metric.values)
                ButtonSegment(value: metric, label: Text(metric.label)),
            ],
            selected: {_metric},
            onSelectionChanged: (values) =>
                setState(() => _metric = values.single),
          ),
          const SizedBox(height: 12),
          SizedBox(height: 172, child: _chart()),
        ],
      ),
    ),
  );

  Widget _chart() {
    final history = widget.history.where(_metric.wasUpdated);
    final available = history
        .where((sample) => _metric.value(sample) != null)
        .toList();
    if (available.length < 2) {
      return Center(
        child: Text(
          available.isEmpty ? '暂无${_metric.label}样本' : '等待更多${_metric.label}样本',
          style: const TextStyle(color: Color(0xFF52645A)),
        ),
      );
    }

    final first = available.first.time;
    final last = available.last.time;
    final duration = _seconds(last.difference(first));
    if (duration <= 0) return const Center(child: Text('等待下一条样本'));

    final values = available.map((sample) => _metric.value(sample)!);
    final min = values.reduce(math.min);
    final max = values.reduce(math.max);
    final margin = math.max(0.5, (max - min) * 0.2);
    final spots = <FlSpot>[];
    DateTime? previous;
    for (final sample in history) {
      final value = _metric.value(sample);
      if (value == null) {
        if (spots.isNotEmpty && spots.last != FlSpot.nullSpot) {
          spots.add(FlSpot.nullSpot);
        }
        previous = null;
        continue;
      }
      if (previous != null &&
          sample.time.difference(previous) > sampleTimeout) {
        spots.add(FlSpot.nullSpot);
      }
      spots.add(FlSpot(_seconds(sample.time.difference(first)), value));
      previous = sample.time;
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Align(
          alignment: Alignment.centerLeft,
          child: Text(
            _metric.unit,
            style: TextStyle(color: _metric.accent, fontSize: 11),
          ),
        ),
        const SizedBox(height: 4),
        Expanded(
          child: LineChart(
            LineChartData(
              minX: 0,
              maxX: duration,
              minY: min - margin,
              maxY: max + margin,
              borderData: FlBorderData(show: false),
              gridData: const FlGridData(drawVerticalLine: false),
              titlesData: FlTitlesData(
                rightTitles: const AxisTitles(),
                topTitles: const AxisTitles(),
                bottomTitles: const AxisTitles(),
                leftTitles: AxisTitles(
                  sideTitles: SideTitles(
                    showTitles: true,
                    reservedSize: 46,
                    minIncluded: false,
                    maxIncluded: false,
                    getTitlesWidget: (value, meta) => SideTitleWidget(
                      meta: meta,
                      child: Text(
                        value.toStringAsFixed(1),
                        style: const TextStyle(
                          color: Color(0xFF52645A),
                          fontSize: 10,
                        ),
                      ),
                    ),
                  ),
                ),
              ),
              lineBarsData: [
                LineChartBarData(
                  spots: spots,
                  color: _metric.accent,
                  barWidth: 2,
                  isStrokeCapRound: true,
                  dotData: const FlDotData(show: true),
                ),
              ],
            ),
            duration: Duration.zero,
          ),
        ),
        const SizedBox(height: 8),
        Padding(
          padding: const EdgeInsets.only(left: 46),
          child: Row(
            mainAxisAlignment: MainAxisAlignment.spaceBetween,
            children: [
              for (final time in [first, last])
                Text(
                  _clock(time),
                  style: const TextStyle(
                    color: Color(0xFF52645A),
                    fontSize: 11,
                    fontFeatures: [FontFeature.tabularFigures()],
                  ),
                ),
            ],
          ),
        ),
      ],
    );
  }
}

double _seconds(Duration duration) =>
    duration.inMicroseconds / Duration.microsecondsPerSecond;

String _clock(DateTime time) =>
    time.toLocal().toIso8601String().substring(11, 19);
