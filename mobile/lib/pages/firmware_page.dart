import 'dart:async';

import 'package:flutter/material.dart';

import '../telemetry.dart';

const _green = (surface: Color(0xFFE2F1E9), ink: Color(0xFF1C6554));
const _blue = (surface: Color(0xFFE7F1FA), ink: Color(0xFF245D89));
const _peach = (surface: Color(0xFFFBEDE4), ink: Color(0xFF994522));

String _formatTime(DateTime time) {
  final date = time.toLocal().toIso8601String();
  return '${date.substring(0, 10)} ${date.substring(11, 19)}';
}

class FirmwarePage extends StatefulWidget {
  const FirmwarePage({super.key, required this.client});

  final TelemetryClient client;

  @override
  State<FirmwarePage> createState() => _FirmwarePageState();
}

class _FirmwarePageState extends State<FirmwarePage> {
  late final Timer _timer;
  late Future<FirmwareSnapshot> _reading;
  bool _pending = false;

  @override
  void initState() {
    super.initState();
    _refresh();
    _timer = Timer.periodic(const Duration(seconds: 5), (_) => _refresh());
  }

  void _refresh() {
    if (_pending) return;
    _pending = true;
    final reading = widget.client.fetchFirmware().whenComplete(() {
      _pending = false;
    });
    setState(() {
      _reading = reading;
    });
  }

  @override
  void dispose() {
    _timer.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(
        title: const Text('OTA 固件版本'),
        actions: [
          IconButton(
            tooltip: '刷新固件版本',
            onPressed: _refresh,
            icon: const Icon(Icons.refresh_rounded),
          ),
        ],
      ),
      body: FutureBuilder<FirmwareSnapshot>(
        future: _reading,
        builder: (context, snapshot) {
          final firmware = snapshot.data;
          final version = firmware?.version;
          final updatedAt = firmware?.upgradedAt;
          final history = firmware?.history ?? const <FirmwareJob>[];
          final message = snapshot.hasError
              ? '暂时无法获取，请刷新重试'
              : firmware == null
              ? '正在查询'
              : null;
          return SafeArea(
            top: false,
            child: ListView.builder(
              padding: const EdgeInsets.fromLTRB(18, 16, 18, 24),
              itemCount: 1 + (history.isEmpty ? 1 : history.length),
              itemBuilder: (context, index) => Center(
                child: ConstrainedBox(
                  constraints: const BoxConstraints(maxWidth: 640),
                  child: Padding(
                    padding: const EdgeInsets.only(bottom: 8),
                    child: index == 0
                        ? Column(
                            crossAxisAlignment: CrossAxisAlignment.stretch,
                            children: [
                              _FirmwareCard(
                                colors: _green,
                                icon: Icons.memory_rounded,
                                title: '当前已确认版本',
                                detail: version == null
                                    ? message ?? '等待设备回报'
                                    : 'v$version',
                                featured: version != null,
                              ),
                              const SizedBox(height: 8),
                              _FirmwareCard(
                                colors: _blue,
                                icon: Icons.update_rounded,
                                title: '最近成功升级',
                                detail: updatedAt == null
                                    ? message ?? '暂无成功升级'
                                    : _formatTime(updatedAt),
                              ),
                              const SizedBox(height: 20),
                              Text(
                                '历史记录',
                                style: Theme.of(context).textTheme.titleMedium
                                    ?.copyWith(fontWeight: FontWeight.w700),
                              ),
                            ],
                          )
                        : history.isEmpty
                        ? _FirmwareCard(
                            colors: _blue,
                            icon: Icons.history_rounded,
                            title: message ?? '暂无升级记录',
                          )
                        : _historyCard(history[index - 1]),
                  ),
                ),
              ),
            ),
          );
        },
      ),
    );
  }

  Widget _historyCard(FirmwareJob job) {
    final (status, icon, colors) = switch (job.status) {
      'succeeded' => ('升级成功', Icons.check_circle_outline_rounded, _green),
      'failed' => ('升级失败', Icons.error_outline_rounded, _peach),
      'blocked' => ('设备拒绝', Icons.block_rounded, _peach),
      'stopped' => ('已停止', Icons.stop_circle_outlined, _peach),
      'waiting' => ('等待设备下载', Icons.schedule_rounded, _blue),
      'downloading' => ('下载中', Icons.downloading_rounded, _blue),
      'confirming' => ('等待设备确认', Icons.sync_rounded, _blue),
      _ => ('未知状态', Icons.info_outline_rounded, _blue),
    };
    final timeLabel = job.status == 'succeeded' ? '完成时间' : '更新时间';
    return _FirmwareCard(
      colors: colors,
      icon: icon,
      title: 'v${job.version} · $status',
      detail: [
        if (job.slot != null) '${job.slot} 槽',
        '$timeLabel ${_formatTime(job.updatedAt)}',
      ].join(' · '),
    );
  }
}

class _FirmwareCard extends StatelessWidget {
  const _FirmwareCard({
    required this.colors,
    required this.icon,
    required this.title,
    this.detail,
    this.featured = false,
  });

  final ({Color surface, Color ink}) colors;
  final IconData icon;
  final String title;
  final String? detail;
  final bool featured;

  @override
  Widget build(BuildContext context) {
    final text = Theme.of(context).textTheme;
    return Container(
      width: double.infinity,
      padding: const EdgeInsets.all(16),
      decoration: BoxDecoration(
        color: colors.surface,
        borderRadius: BorderRadius.circular(12),
      ),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Icon(icon, size: 22, color: colors.ink),
          const SizedBox(width: 12),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  title,
                  style: text.titleSmall?.copyWith(
                    color: colors.ink,
                    fontWeight: FontWeight.w700,
                  ),
                ),
                if (detail case final detail?) ...[
                  const SizedBox(height: 4),
                  Text(
                    detail,
                    style: (featured ? text.headlineMedium : text.bodyMedium)
                        ?.copyWith(
                          color: const Color(0xFF182820),
                          fontWeight: featured ? FontWeight.w700 : null,
                        ),
                  ),
                ],
              ],
            ),
          ),
        ],
      ),
    );
  }
}
