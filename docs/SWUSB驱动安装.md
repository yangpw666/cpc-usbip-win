# SWUSB 驱动安装说明

本文说明如何在 Windows x64 上安装、验证和卸载 SWUSB 虚拟 USB 主机控制器驱动，并用 `mg-usbip.exe` 挂载远程 USB 设备。

当前发行包只包含一套 WDM 驱动和一份 INF：

| 文件 | 作用 |
| --- | --- |
| `SWUSB.sys` | 内核驱动 |
| `SWUSB.inf` | 安装信息，匹配 `root\SWUSB` |
| `SWUSB.cat` | 驱动目录签名 |
| `mg-usbip.exe` | 安装、卸载、列举、挂载和卸载远程设备 |
| `SWUSB_test.cer` | 测试证书 `CN=USBIP Test`，用于本机信任该驱动 |

请把上述文件放在同一目录。`mg-usbip.exe install` 会从可执行文件所在目录读取 `SWUSB.sys`、`SWUSB.inf` 和 `SWUSB.cat`。

## 环境要求

- Windows 10 / 11 x64
- 管理员权限
- 远程 USB/IP 服务端已导出设备，TCP `3240` 可访问

本驱动使用测试证书签名。安装前需要导入证书，并开启测试签名。

## 1. 导入测试证书

用管理员 PowerShell 进入驱动目录后执行：

```powershell
Import-Certificate -FilePath .\SWUSB_test.cer -CertStoreLocation Cert:\LocalMachine\Root
Import-Certificate -FilePath .\SWUSB_test.cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher
```

两处都要导入到 **本地计算机** 存储，不要只导入当前用户。

也可以打开 `certlm.msc`，分别导入到：

1. 受信任的根证书颁发机构
2. 受信任的发布者

安装程序会检查本地计算机“受信任的根证书颁发机构”中是否存在 `USBIP Test`。证书缺失时会提示：

```text
"USBIP Test" certificate not found. Please install first!
```

## 2. 开启测试签名

```powershell
bcdedit.exe /set TESTSIGNING ON
```

然后重启计算机。重启后桌面右下角通常会出现“测试模式”水印。

如果机器开启了安全启动或内核隔离（内存完整性），测试签名驱动可能无法加载。此时需要先关闭对应选项，再重新安装驱动。

## 3. 安装驱动

用管理员 PowerShell 进入驱动目录：

```powershell
.\mg-usbip.exe install -w
```

成功时会输出：

```text
vhci(wdm) driver installed successfully
```

安装程序会：

1. 把 `SWUSB.inf` / `SWUSB.sys` / `SWUSB.cat` 安装到系统驱动库
2. 创建根设备 `ROOT\SWUSB\root`（设备管理器中显示为 **SWUSB**）
3. 该设备直接枚举之后挂载的 USB 设备，不再额外创建主机控制器和 Root Hub 节点

安装和卸载只处理 SWUSB 自己的驱动包与设备节点。`SWUSB.inf` 使用 `SWUSB_Provider`、`SWUSB_ServiceDesc` 这类专用字符串键。安装时会把 `ROOT\SWUSB` 绑定到当前这份 System 类 INF，并删除已经没有设备引用的旧 SWUSB 驱动包。卸载驱动包前会检查该 `oemXX.inf` 是否仍被其他设备引用；如果还被引用，就保留这个包。若某个硬件 ID 已经绑定到其他驱动，安装程序也不会强制改绑。

如需覆盖已安装的驱动包，可加上 `-f`：

```powershell
.\mg-usbip.exe install -w -f
```

## 4. 确认安装结果

打开设备管理器，按类型查看时，**系统设备** 中应能看到一个 **SWUSB**。

也可以执行：

```powershell
Get-PnpDevice | Where-Object { $_.FriendlyName -like "SWUSB*" } | Format-Table Status, Class, FriendlyName, InstanceId -AutoSize
```

只应有一个 SWUSB 设备，且 `Status` 为 `OK`。挂载远程 USB 设备后，对应的 USB 设备会出现在它下面。

## 5. 挂载远程 USB 设备

先确认服务端已导出设备，再在客户端执行：

```powershell
.\mg-usbip.exe list -r <服务器IP>
.\mg-usbip.exe attach -r <服务器IP> -b <busid>
.\mg-usbip.exe port
```

挂载成功后，`attach` 会再启动一个后台 `mg-usbip.exe --swusb-forward` 进程负责转发 USB/IP 数据。这个进程需要保持运行，远程设备才能继续工作。

卸载某个已挂载端口：

```powershell
.\mg-usbip.exe detach -p <port>
```

卸载全部已挂载设备：

```powershell
.\mg-usbip.exe detach -p *
```

## 6. 卸载驱动

先分离已挂载设备，再用管理员 PowerShell 执行：

```powershell
.\mg-usbip.exe uninstall -w
```

成功时会输出：

```text
vhci(wdm) drivers uninstalled
```

如果提示找不到驱动，可加上 `-f` 强制继续：

```powershell
.\mg-usbip.exe uninstall -w -f
```

卸载完成后，如不再需要测试签名：

```powershell
bcdedit.exe /set TESTSIGNING OFF
```

然后重启计算机。

## 常见问题

**提示必须以管理员身份运行**  
安装和卸载驱动需要提升后的 PowerShell 或 CMD。

**提示找不到 `SWUSB.sys` / `SWUSB.inf` / `SWUSB.cat`**  
这三个文件必须和 `mg-usbip.exe` 放在同一目录。

**提示证书未安装**  
确认 `SWUSB_test.cer` 已导入 `Cert:\LocalMachine\Root`，并且主题为 `CN=USBIP Test`。

**安装成功但设备有感叹号，或 `attach` 提示无法打开驱动**  
确认已开启测试签名并重启；检查设备管理器中 SWUSB 设备是否正常；必要时关闭安全启动和内存完整性后重装。

**`root driver already exist`**  
驱动已经安装。如需重装，先执行 `.\mg-usbip.exe uninstall -w`，或使用 `install -w -f`。
