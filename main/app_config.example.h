// main/app_config.example.h —— 应用配置模板。
//
// 使用方法:复制本文件为 main/app_config.h(已被 .gitignore 忽略)并填入真实值。
// ⚠ main/app_config.h 含 Wi-Fi 凭证,【严禁】提交到仓库 —— 仓库规则明令禁止
//   提交凭证。app_config.h 缺失时构建会给出明确报错。
//
// 后端为伴读 bandu 服务(FastAPI /ws 语音轮次通道,协议见后端
// docs/伴读WS轮次架构.md)。wss:// 为自签名证书时,固件跳过证书校验
// (内网部署取舍,见 AGENTS.md 交付说明)。
#pragma once

// Wi-Fi STA 凭证(2.4GHz)
#define APP_WIFI_SSID   "your-wifi-ssid"
#define APP_WIFI_PASS   "your-wifi-password"

// 伴读后端 WebSocket 地址。端口/路径与后端 server.py 部署一致。
#define APP_BACKEND_URI "wss://192.168.71.4:32770/ws"
