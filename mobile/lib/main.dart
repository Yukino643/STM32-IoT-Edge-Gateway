import 'package:flutter/material.dart';
import 'package:http/http.dart' as http;

import 'pages/home_page.dart';
import 'telemetry.dart';

void main() {
  const baseUrl = String.fromEnvironment('GATEWAY_API_BASE_URL');
  runApp(
    GatewayApp(
      client: baseUrl.isEmpty ? null : TelemetryClient(baseUrl, http.Client()),
    ),
  );
}

class GatewayApp extends StatelessWidget {
  const GatewayApp({super.key, this.client});

  final TelemetryClient? client;

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: '工业边缘网关',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        colorScheme: ColorScheme.fromSeed(seedColor: const Color(0xFF184E42)),
        scaffoldBackgroundColor: const Color(0xFFF4F7F6),
        appBarTheme: const AppBarTheme(
          backgroundColor: Color(0xFFF4F7F6),
          foregroundColor: Color(0xFF132921),
          surfaceTintColor: Colors.transparent,
          titleTextStyle: TextStyle(
            color: Color(0xFF132921),
            fontSize: 21,
            fontWeight: FontWeight.w700,
            letterSpacing: 0,
          ),
        ),
      ),
      home: HomePage(client: client),
    );
  }
}
