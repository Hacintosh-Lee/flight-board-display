#!/usr/bin/env python3
"""生成 include/fb_gbk.h: 航班牌固件用到的中文(GBK 编码)。

串口屏只认 GBK, 而源码是 UTF-8, 所以界面文字和机场中文名都在这里转好再编进固件。
改了文字或加了机场后重跑:  python3 tools/make_fb_gbk.py
"""
import csv
import json
import os
import unicodedata

import opencc

_cc = opencc.OpenCC("t2s")
_tw = opencc.OpenCC("s2twp")  # 繁体中文: 台湾用字和用词(数据 -> 資料)


def trad(text):
    """简体 -> 繁体。台北、台中按台湾习惯写"台"。GBK 里没有的繁体字(极少)就保留简体那个字, 屏幕总能显示"""
    t = _tw.convert(text).replace("臺", "台")
    try:
        t.encode("gbk")
        return t
    except UnicodeEncodeError:
        return "".join(c if c.encode("gbk", "ignore") else o for c, o in zip(t, text)) if len(t) == len(text) else text


def trad_place(name, conv=trad):
    """地名简体 -> 繁体。译名里的"里托扎采干于"是记音的字, 不能按词转成"裡託紮採幹"; "图库""布尔"也不是词"""
    t = conv(name)
    if len(t) != len(name):
        return t
    t = "".join(o if o in "里托扎采干于" else c for c, o in zip(t, name))
    for zh, zht in (("图库", "圖庫"), ("布尔", "布爾")):
        i = name.find(zh)
        if i >= 0:
            t = t[:i] + zht + t[i + len(zh):]
    return t


STRINGS = {
    "S_JICHANG": "机场",
    "S_DEP": "出发",
    "S_ARR": "到达",
    "S_C_TIME": "时间",
    "S_C_FLIGHT": "航班",
    "S_C_DEST": "目的地",
    "S_C_ORIG": "出发地",
    "S_C_TERM": "航站",
    "S_C_STATUS": "状态",
    "S_ST_SCHED": "计划",
    "S_ST_BOARD": "登机",
    "S_ST_DEPARTED": "起飞",
    "S_ST_ARRIVED": "到达",
    "S_ST_DELAY": "延误",
    "S_ST_EST": "预计",
    "S_ST_CANCEL": "取消",
    "S_ST_UNKNOWN": "--",
    "S_UPDATED": "更新",
    "S_STALE": "数据过期",
    "S_WK0": "周日", "S_WK1": "周一", "S_WK2": "周二", "S_WK3": "周三",
    "S_WK4": "周四", "S_WK5": "周五", "S_WK6": "周六",
    "S_WAIT1": "等待航班数据",
    "S_WAIT2": "接电脑运行 host.py",
    "S_WAIT3": "或配置 WiFi 后自动更新",
    "S_NOFLIGHT": "暂无航班",
    "S_W_NOWIFI": "还没有配置 WiFi",
    "S_W_CONN": "正在连接 WiFi",
    "S_W_FETCH": "正在获取航班数据",
    "S_W_QUOTA": "查询次数用完了",
    "S_W_QUOTA2": "稍后会自动恢复",
    "S_W_AP": "用手机连接这个 WiFi",
    "S_W_AP2": "然后打开 192.168.4.1",
    "S_W_NOKEY": "还没有数据源密钥",
    "S_W_NOKEY2": "在设置页面里填写",
    "S_W_NET": "网络不通 正在重试",
    "S_W_HTTP": "数据源暂时出错 稍后重试",
    "S_W_HTTP2": "(可能是API额度用完 建议查看API后台)",
    "S_W_NOFL": "暂时没有航班",
    "S_W_TAP": "点一下屏幕进入设置",
    "S_W_TAP_APT": "点一下屏幕可以更换机场",
    "S_SETTINGS": "设置",
    "S_BACK": "返回",
    "S_M_APT": "更换机场",
    "S_M_WIFI": "连接 WiFi",
    "S_M_CAL": "触摸校准",
    # 登机口指示牌(GATE_SIGN 版)
    "S_G_EST": "预计出发",
    "S_G_SCHED": "计划出发",
    "S_G_EST_A": "预计到达",
    "S_G_SCHED_A": "计划到达",
    "S_G_DELAY": "航班延误",
    "S_G_BOARD": "正在登机",
    "S_G_CANCEL": "航班取消",
    "S_G_NEXT": "下一班",
    "S_G_WELCOME": "欢迎您",
    "S_G_GATE": "登机口",
    "S_G_OPEN": "再用浏览器打开",
    "S_M_CAL_SUB": "点不准的时候用",
    "S_NOTCONN": "未连接",
    "S_IDLE_HINT": "一段时间不操作会自动回到航班牌",
    "S_PREV": "上一页",
    "S_NEXT": "下一页",
    "S_RESCAN": "重新搜索",
    "S_SCANNING": "正在搜索 WiFi ...",
    "S_NONET": "没有找到 WiFi",
    "S_OPEN": "开放",
    "S_PICK_APT": "选择机场",
    "S_APT_COMMON": "常用",
    "S_APT_CODE": "输入三字码",
    "S_CODE_HINT": "输入机场三字码 如 NRT",
    "S_CODE_BAD": "没有这个机场",
    "S_OK": "确定",
    "S_PICK_WIFI": "选择 WiFi",
    "S_PWD_HINT": "输入密码",
    "S_CONNECT": "连接",
    "S_SPACE": "空格",
    "S_CONNECTING": "正在连接",
    "S_CONN_OK": "已连接",
    "S_CONN_FAIL": "连接失败 请检查密码",
    "S_CAL_WAIT": "依次点击四个角上的十字",
}

# IATA -> 中文城市名 (最多 5 个汉字, 列宽就这么多)
AIRPORTS = """
PEK 北京|PKX 北京大兴|TSN 天津|SJW 石家庄|TYN 太原|HET 呼和浩特|BAV 包头|HLD 海拉尔
SHE 沈阳|DLC 大连|CGQ 长春|HRB 哈尔滨|YNJ 延吉|MDG 牡丹江|JMU 佳木斯
SHA 上海虹桥|PVG 上海浦东|NKG 南京|WUX 无锡|CZX 常州|NTG 南通|XUZ 徐州|YNZ 盐城|LYG 连云港|YTY 扬州
HGH 杭州|NGB 宁波|WNZ 温州|YIW 义乌|HSN 舟山|JUZ 衢州|HYN 台州
HFE 合肥|TXN 黄山|FOC 福州|XMN 厦门|JJN 泉州|WUS 武夷山|KHN 南昌|KOW 赣州|JRJ 瑞金|JDZ 景德镇
TNA 济南|TAO 青岛|YNT 烟台|WEH 威海|LYI 临沂|JNG 济宁
CGO 郑州|LYA 洛阳|WUH 武汉|YIH 宜昌|XFN 襄阳|ENH 恩施|CSX 长沙|DYG 张家界|HNY 衡阳
CAN 广州|SZX 深圳|ZUH 珠海|SWA 揭阳|ZHA 湛江|HUZ 惠州|FUO 佛山
NNG 南宁|KWL 桂林|BHY 北海|LZH 柳州|HAK 海口|SYX 三亚|BAR 琼海
CKG 重庆|WXN 万州|CTU 成都|TFU 成都天府|MIG 绵阳|YBP 宜宾|LZO 泸州|XIC 西昌|JZH 九寨沟
KWE 贵阳|ZYI 遵义|WMT 遵义茅台|KMG 昆明|LJG 丽江|DLU 大理|JHG 西双版纳|LUM 芒市|TCZ 腾冲|BSD 保山
LXA 拉萨|XIY 西安|UYN 榆林|ENY 延安|LHW 兰州|DNH 敦煌|JGN 嘉峪关|XNN 西宁|INC 银川
URC 乌鲁木齐|KHG 喀什|YIN 伊宁|KRL 库尔勒|AKU 阿克苏|HTN 和田
HKG 香港|MFM 澳门|TPE 台北桃园|TSA 台北松山|KHH 高雄|RMQ 台中
NRT 东京成田|HND 东京羽田|KIX 大阪|NGO 名古屋|FUK 福冈|CTS 札幌|OKA 冲绳|SDJ 仙台|HIJ 广岛
KOJ 鹿儿岛|KMQ 小松|OKJ 冈山|TAK 高松|NGS 长崎|FSZ 静冈|KIJ 新潟|TOY 富山|IBR 茨城|KMJ 熊本|MYJ 松山
ICN 首尔仁川|GMP 首尔金浦|PUS 釜山|CJU 济州|TAE 大邱|CJJ 清州|MWX 务安
SIN 新加坡|KUL 吉隆坡|PEN 槟城|BKI 亚庇|BKK 曼谷|DMK 曼谷廊曼|HKT 普吉|CNX 清迈|KBV 甲米|USM 苏梅|UBP 乌汶|PHY 碧差汶|PXR 素林
SGN 胡志明|HAN 河内|DAD 岘港|CXR 芽庄|PQC 富国岛|PNH 金边|KTI 金边|REP 暹粒|SAI 暹粒|VTE 万象|LPQ 琅勃拉邦
MNL 马尼拉|CEB 宿务|KLO 长滩岛|CGK 雅加达|DPS 巴厘岛|SUB 泗水|RGN 仰光|MDL 曼德勒
DEL 德里|BOM 孟买|CCU 加尔各答|MAA 金奈|BLR 班加罗尔|CMB 科伦坡|MLE 马累|KTM 加德满都|DAC 达卡
ISB 伊斯兰堡|KHI 卡拉奇|LHE 拉合尔|ALA 阿拉木图|NQZ 阿斯塔纳|TAS 塔什干|FRU 比什凯克|UBN 乌兰巴托
DXB 迪拜|AUH 阿布扎比|DOH 多哈|RUH 利雅得|JED 吉达|KWI 科威特|IST 伊斯坦布尔|TLV 特拉维夫|IKA 德黑兰
CAI 开罗|ADD 亚的斯|NBO 内罗毕|JNB 约翰内斯堡|MRU 毛里求斯|CMN 卡萨布兰卡
SVO 莫斯科|LED 圣彼得堡|VVO 海参崴|OVB 新西伯利亚|IKT 伊尔库茨克|KHV 伯力
LHR 伦敦|LGW 伦敦盖特|MAN 曼彻斯特|CDG 巴黎|FRA 法兰克福|MUC 慕尼黑|AMS 阿姆斯特丹|BRU 布鲁塞尔
ZRH 苏黎世|GVA 日内瓦|VIE 维也纳|FCO 罗马|MXP 米兰|VCE 威尼斯|MAD 马德里|BCN 巴塞罗那|LIS 里斯本
CPH 哥本哈根|ARN 斯德哥尔摩|OSL 奥斯陆|HEL 赫尔辛基|WAW 华沙|PRG 布拉格|BUD 布达佩斯|ATH 雅典|BEG 贝尔格莱德
JFK 纽约|EWR 纽约纽瓦克|BOS 波士顿|IAD 华盛顿|ORD 芝加哥|DTW 底特律|ATL 亚特兰大|DFW 达拉斯|IAH 休斯敦
LAX 洛杉矶|SFO 旧金山|SEA 西雅图|LAS 拉斯维加斯|HNL 檀香山|ANC 安克雷奇|GUM 关岛|SPN 塞班
YVR 温哥华|YYZ 多伦多|YUL 蒙特利尔|MEX 墨西哥城|GRU 圣保罗
ZAT 昭通|WNH 文山|SYM 普洱|LNJ 临沧|DIG 香格里拉|HZG 汉中|AKA 安康|LLV 吕梁|CIH 长治|DAT 大同|YCU 运城|HDG 邯郸
TVS 唐山|SHP 秦皇岛|ZQZ 张家口|CIF 赤峰|TGO 通辽|DSN 鄂尔多斯|WUA 乌海|HLH 乌兰浩特|XIL 锡林浩特|DDG 丹东|JNZ 锦州
NBS 长白山|TNH 通化|DQA 大庆|NDG 齐齐哈尔|HEK 黑河|OHE 漠河|JGS 井冈山|YIC 宜春|SQD 上饶|AQG 安庆|FUG 阜阳|WHA 芜湖
LCX 龙岩|SQJ 三明|DOY 东营|WEF 潍坊|RIZ 日照|NNY 南阳|XAI 信阳|SHS 荆州|WDS 十堰|CGD 常德|HJJ 怀化|LLF 永州|YYA 岳阳
MXZ 梅州|WUZ 梧州|AEB 百色|HCJ 河池|LLB 荔波|TEN 铜仁|KJH 凯里|BFJ 毕节|ACX 兴义|LPF 六盘水|AVA 安顺
DCY 稻城|KGT 康定|NAO 南充|GYS 广元|DAX 达州|LZY 林芝|RKZ 日喀则|BPX 昌都|GOQ 格尔木|YUS 玉树|IQN 庆阳|THQ 天水
ZHY 中卫|GYU 固原|AAT 阿勒泰|KRY 克拉玛依|TCG 塔城|HMI 哈密|TLQ 吐鲁番|KCA 库车|BPL 博乐
SYD 悉尼|MEL 墨尔本|BNE 布里斯班|PER 珀斯|ADL 阿德莱德|CNS 凯恩斯|AKL 奥克兰|CHC 基督城|NAN 楠迪
CBR 堪培拉|HBA 霍巴特|LST 朗塞斯顿|OOL 黄金海岸|MCY 阳光海岸|DRW 达尔文|TSV 汤斯维尔|NTL 纽卡斯尔|ASP 爱丽斯泉
AYQ 乌鲁鲁|MQL 米尔迪拉|ABX 奥尔伯里|DPO 德文波特|BNK 巴利纳|HTI 汉密尔顿岛|PPP 普罗瑟派恩|MKY 麦凯|ROK 罗克汉普顿
KGI 卡尔古利|BME 布鲁姆|KTA 卡拉萨|PHE 黑德兰港|WLG 惠灵顿|ZQN 皇后镇|DUD 但尼丁|POM 莫尔兹比港|NOU 努美阿|PPT 帕皮提
CRK 克拉克|CGY 卡加延德奥罗|SZB 梳邦|AMD 艾哈迈达巴德|BBI 布巴内斯瓦尔|HSR 拉杰科特|HSS 希萨尔|HWR 哈尔瓦拉|IXZ 布莱尔港|TRZ 蒂鲁吉拉帕利|VTZ 维沙卡帕特南
HAQ 哈尼马杜|MZR 马扎里沙里夫|OEC 欧库西|BXY 拜科努尔|KZO 克孜勒奥尔达|PPK 彼得罗巴甫尔|CRZ 土库曼纳巴德|SUI 苏呼米|RSI 红海|AOE 埃斯基谢希尔|COV 阿达纳|SAW 伊斯坦布尔SAW
CEK 车里雅宾斯克|KJA 克拉斯诺亚尔斯克|KRR 克拉斯诺达尔|NJC 下瓦尔托夫斯克|PKC 堪察加|UUS 南萨哈林斯克
OTP 布加勒斯特|BBU 布加勒斯特BBU|TSR 蒂米什瓦拉|BFS 贝尔法斯特|GLA 格拉斯哥|PIK 格拉斯哥PIK|BTS 布拉迪斯拉发|CRL 沙勒罗瓦|DBV 杜布罗夫尼克|EVE 哈尔斯塔|KRS 克里斯蒂安桑
FSC 菲加里|HAJ 汉诺威|JCL 布杰约维采|MST 马斯特里赫特|NYO 斯德哥尔摩NYO|VST 斯德哥尔摩VST|SCR 塞伦|SUF 拉默齐亚|PDL 蓬塔德尔加达|FUE 富埃特文图拉|TFN 特内里费北|TFS 特内里费南|SCQ 孔波斯特拉|VLC 瓦伦西亚
ALB 奥尔巴尼|CHS 查尔斯顿|CVG 辛辛那提|DCA 华盛顿里根|DJT 西棕榈滩|IND 印第安纳波利斯|MSP 明尼阿波利斯|OKC 俄克拉何马城|STL 圣路易斯|YHM 哈密尔顿|YYJ 维多利亚
AGU 阿瓜斯卡连特斯|NLU 墨西哥城NLU|VSA 比亚埃尔莫萨|SAL 圣萨尔瓦多|ILS 圣萨尔瓦多ILS|ZSA 圣萨尔瓦多岛|SAP 圣佩德罗苏拉|SCU 古巴圣地亚哥|AUA 阿鲁巴|GND 格林纳达|PLS 普罗维登西亚莱斯|SKB 巴斯特尔|SXM 圣马丁岛
ANF 安托法加斯塔|CCP 康塞普西翁|PUQ 蓬塔阿雷纳斯|SCL 圣地亚哥|STI 圣地亚哥STI|BRC 巴里洛切|COR 科尔多瓦|CRD 里瓦达维亚|EZE 布宜诺斯艾利斯|JUJ 胡胡伊|RES 雷西斯滕西亚|RGL 里奥加耶戈斯|TUC 图库曼
CNF 贝洛奥里藏特|FLN 弗洛里亚诺波利斯|GIG 里约热内卢|SLZ 圣路易斯SLZ|SSA 萨尔瓦多|VIX 维多利亚VIX|BLA 巴塞罗那BLA|PMV 玛格丽塔岛|VLN 巴伦西亚|ENO 恩卡纳西翁|ESM 埃斯梅拉达斯|PBM 帕拉马里博|VVI 圣克鲁斯
BOY 博博迪乌拉索|BUQ 布拉瓦约|BVC 博阿维斯塔|BVB 博阿维斯塔BVB|DAR 达累斯萨拉姆|ENU 埃努古|HBE 亚历山大|MJI 的黎波里|MQP 姆博贝拉|PNR 黑角|RAK 马拉喀什|SHO 姆巴巴内|VFA 维多利亚瀑布|WDH 温得和克|ZSE 圣皮埃尔
"""

# 只管中文名的补充表: 改正维基数据里的错名、补上原来空着的。优先级和 AIRPORTS 一样,
# 但不参与英文/泰文/日文名的对齐和"谁是主机场"的判断(见 make_airports.py), 免得把那边的名字带偏。
# 重名的自己带上三字码, 最多 8 个字
ZH_ONLY = """
AMM 安曼|CWB 库里蒂巴|UYU 乌尤尼|GEA 努美阿GEA|IMT 铁山|HUX 瓦图尔科|MEQ 米拉务|DBM 德卜勒马科斯|MCE 默塞德|BJC 丹佛BJC|SFN 圣菲|WIN 温顿|CAP 海地角|AJF 焦夫|KWJ 光州|USN 蔚山|HHR 霍桑|MVQ 莫吉廖夫|FOD 道奇堡
NOS 诺西贝|NUM 尼奥姆|MOZ 莫雷阿岛|LKA 拉兰图卡|IWD 艾恩伍德|RMP 兰帕特|HPA 哈派|SAB 萨巴岛|MAS 马努斯岛|BLE 博伦厄|HOB 霍布斯|CMX 汉考克CMX|HYA 海恩尼斯|YYF 彭蒂克顿|LRE 朗里奇|UIH 归仁|KOA 科纳|YHY 海里弗|ZIA 茹科夫斯基|BCD 巴科洛德|FRS 弗洛雷斯FRS|HTY 安塔基亚
PES 彼得罗扎沃茨克|ARH 阿尔汉格尔斯克|HYD 海得拉巴|IDR 印多尔|ROR 帕劳|MNI 蒙特塞拉特|ANU 安提瓜|CXI 圣诞岛CXI|GCM 大开曼|PMC 蒙特港|EUX 圣尤斯特歇斯|RDM 雷德蒙德|RYK 拉希姆亚尔汗|LCK 哥伦布LCK|KUU 库卢|NEV 尼维斯|RHD 里奥翁多|SQG 新当|PKY 帕朗卡拉亚|ULZ 乌里雅苏台|SMQ 桑皮特
ABT 巴哈|ORG 帕拉马里博ORG|MOL 莫尔德|SVD 圣文森特|IPC 复活节岛|RUN 留尼汪|SUV 苏瓦|GOJ 下诺夫哥罗德|BSZ 比什凯克|ROB 蒙罗维亚|BDT 格巴多利特|IAR 雅罗斯拉夫尔|HAS 哈伊勒|ELQ 卡西姆|RMU 穆尔西亚|SJT 圣安吉洛|PBC 普埃布拉|CRM 卡塔曼|DIN 奠边府|HVD 科布多|LPB 拉巴斯|LOE 黎府
LIN 米兰利纳特|GPS 加拉帕戈斯|TMC 坦波拉卡|JKR 贾纳克布尔|NYT 内比都|BDA 百慕大|YYQ 丘吉尔|TDD 特立尼达TDD|RIC 里士满|ILM 威尔明顿|YAZ 托菲诺|YFB 伊卡卢伊特|NOC 诺克
FYN 富蕴|HQL 塔什库尔干|HUO 霍林郭勒|LSG 乐山|NZL 扎兰屯|ACF 阿拉尔|CNI 长海|HJB 和静|JBK 奇台|RHT 阿拉善右旗
CXB 科克斯巴扎尔|KTG 吉打邦|GNS 古农西托利|KXB 科拉卡|TNJ 丹戎槟榔|TRT 托拉查|BUI 博孔迪尼|DEX 德凯|ENE 英德|KSR 塞拉亚|KWB 卡里蒙爪哇|LSW 司马威|MOH 莫罗瓦利|RKI 西普拉岛|RTI 罗地岛|TJQ 勿里洞|WGP 瓦英阿普|LNU 马里瑙|AOR 亚罗士打|KBR 哥打巴鲁KBR|MPH 卡蒂克兰|SWL 圣维森特SWL
AHA 安比卡布尔|AYJ 阿约提亚|DBR 达尔彭加|JSA 杰伊瑟尔梅尔|MZS 莫拉达巴德|PAB 比拉斯布尔|PGH 潘特纳加尔|SDW 辛杜杜尔格|AIP 阿达姆普尔|HDO 加济阿巴德|JGB 贾格达尔普尔|JLG 贾尔冈|JRG 贾尔苏古达|VSV 舍卫城|BIR 比拉德讷格尔|BHV 巴哈瓦尔布尔|HDD 海得拉巴HDD|KDD 胡兹达尔|MFG 穆扎法拉巴德|KCT 科加拉|HDK 库卢杜富希|VAM 马米吉利|KDO 拉穆环礁
AEU 阿布穆萨岛|KHK 哈尔克岛|JSK 贾斯克|KMC 哈立德国王军事城|SHW 沙鲁拉|URY 古赖亚特|WAE 瓦迪达瓦西尔|BZI 巴勒克埃西尔|DNZ 代尼兹利|KCM 卡赫拉曼马拉什|TDK 塔尔迪库尔干|USJ 乌沙拉尔|IKG 卡拉科尔|OMN 扎明|TVT 塔什干TVT|BKN 巴尔坎纳巴德|DLZ 达兰扎德嘎德
BVJ 博瓦年科沃|EYK 别洛亚尔斯基|HMA 汉特曼西斯克|HTG 哈坦加|KCY 切列姆尚卡|KPW 克佩尔韦耶姆|KXK 阿穆尔河畔共青城|MQJ 霍努|NOJ 诺亚布里斯克|NOZ 新库兹涅茨克|OGZ 弗拉季高加索|OLZ 奥廖克明斯克|PYJ 乌达奇内|RMZ 托博尔斯克|SCW 瑟克特夫卡尔|SEK 中科雷姆斯克|STW 斯塔夫罗波尔|ULV 乌里扬诺夫斯克|ULY 乌里扬诺夫斯克东|VAQ 瓦纳瓦拉|VEO 北叶尼塞斯基|VUS 大乌斯秋格|VYI 维柳伊斯克
BQG 博戈罗茨科耶|DLR 达利涅列琴斯克|EKS 沙赫乔尔斯克|GOY 图拉GOY|LDG 列舒孔斯科耶|MJY 莫特吉诺|NZG 下安加尔斯克|SUY 孙塔尔|TKM 塔克西莫|TLY 普拉斯通|UKG 乌斯季库伊加|VHV 上维柳伊斯克
BMR 巴尔特鲁姆|HEI 海德|HGL 黑尔戈兰|JUI 于斯特|NOD 诺登|NRD 诺德奈|CDT 卡斯特利翁|EAS 圣塞瓦斯蒂安|ODB 科尔多瓦ODB|VIT 维多利亚VIT|VLL 巴利亚多利德|BVE 布里夫|BHD 贝尔法斯特BHD|KOI 柯克沃尔|LSI 萨姆堡|LWK 勒威克|ISC 锡利群岛|LEQ 兰兹角|PPW 帕帕韦斯特雷|SOY 斯特朗赛|IOR 伊尼什莫尔岛|SOB 黑维兹
AOK 卡尔帕索斯|AXD 亚历山德鲁波利斯|JIK 伊卡里亚岛|JKL 卡利姆诺斯岛|JTY 阿斯蒂帕莱阿岛|KIT 基西拉岛|KSO 卡斯托里亚|KZS 卡斯泰洛里佐岛|SKU 斯基罗斯岛|EGS 埃伊尔斯塔济|VPN 沃普纳菲厄泽|EBA 厄尔巴岛|REG 雷焦卡拉布里亚|HOV 厄什塔沃尔达|KSU 克里斯蒂安松|SKN 斯托克马克内斯|RET 勒斯特岛|SZY 奥尔什丁|TER 特塞拉岛|VRL 雷阿尔城|TGM 特尔古穆列什
AGH 恩厄尔霍尔姆|AJR 阿尔维斯尧尔|BMA 斯德哥尔摩BMA|HAD 哈尔姆斯塔德|OER 恩舍尔兹维克|SDL 松兹瓦尔|CNP 斯科斯比松|SFJ 康埃卢苏阿克
MEG 马兰热|SSY 姆班扎刚果|SWX 沙卡韦|KKW 基奎特|KND 金杜|MJM 姆布吉马伊|INO 伊农戈|PFR 伊莱博|SPY 圣佩德罗SPY|BMW 巴吉穆赫塔尔堡|HME 哈西迈萨乌德|TEE 泰贝萨|CCE 开罗CCE|MKU 马科库|GEM 蒙戈梅因|MRE 马赛马拉|NYK 纳纽基|MLW 蒙罗维亚MLW|LTD 古达米斯|DIE 安齐拉纳纳|WMN 马鲁安采特拉|RRG 罗德里格斯岛|VJB 赛赛|MPA 卡蒂马穆利洛|PHG 哈科特港PHG
GLK 加勒卡约|NBE 恩菲达|TOE 托泽尔|MBI 姆贝亚|MFA 马菲亚岛|MUZ 穆索马|TBO 塔波拉|KXO 基索罗|HDS 胡德斯普雷特|MZQ 姆库泽|PZB 彼得马里茨堡|SIS 锡申
BHS 巴瑟斯特|FIZ 菲茨罗伊克罗辛|MHU 霍瑟姆山|NTN 诺曼顿|OOM 库马|PTJ 波特兰PTJ|TCA 滕南特克里克|WGE 沃尔格特|BXG 本迪戈|BQB 巴瑟尔顿|JCK 朱利亚克里克|KRB 卡伦巴|PMK 棕榈岛|SGO 圣乔治SGO|MCV 麦克阿瑟河|MMG 芒特马格内特|LHG 莱特宁里奇|LNO 利奥诺拉|BRK 伯克|WUN 威卢纳|PBO 帕拉伯杜|MJK 鲨鱼湾|MYI 默里岛|OKR 约克岛
HLZ 哈密尔顿HLZ|KAT 凯塔亚|WAG 旺阿努伊|WKA 瓦纳卡|WSZ 韦斯特波特|PCN 皮克顿|KMA 凯里马|KVG 卡维恩|MDU 门迪|KIE 基埃塔|OPU 巴利莫|TBG 塔布比尔|LSA 洛苏亚|KRI 基科里|LMY 默里湖|GZO 吉佐|IRA 基拉基拉|RNL 伦内尔岛|SCZ 圣克鲁斯SCZ|NGI 恩高岛|PTF 马洛洛莱莱岛|VBV 瓦努阿巴拉武
AIU 阿蒂乌岛|MHX 马尼希基岛|MOI 米蒂亚罗岛|MUK 毛凯岛|KWA 夸贾林|ENT 埃内韦塔克环礁|JEJ 艾林拉帕拉普环礁|LIK 利基普环礁|MIJ 米利环礁|UIT 贾卢伊特环礁|UTK 乌蒂里克环礁|MVT 马塔伊瓦环礁|NHV 努库希瓦岛|RGI 朗伊罗阿环礁|TKP 塔卡波托环礁|TKX 塔卡罗阿环礁|TKV 塔塔科托环礁|UAH 瓦胡卡岛|UAP 瓦普岛|NTT 纽阿托普塔普岛|AWK 威克岛|NUS 诺苏普|SLH 索拉|SSR 彭特科斯特岛|TGH 通戈阿岛|VLS 埃皮岛
CTC 卡塔马卡|FTE 卡拉法特|LHS 拉斯赫拉斯|LUQ 圣路易斯LUQ|PMQ 佩里托莫雷诺|SDE 圣地亚哥SDE|GGS 格雷戈雷斯省长镇|OES 西圣安东尼奥|SRZ 圣克鲁斯SRZ|ESR 萨尔瓦多ESR|TUA 图尔坎|IBB 比利亚米尔港|MPN 芒特普莱森特|LDX 圣洛朗|KAI 凯厄图尔|OGL 乔治敦OGL|PEM 马尔多纳多港|MOJ 蒙戈
AFL 上弗洛雷斯塔|CAW 坎普斯|FEN 诺罗尼亚群岛|GVR 瓦拉达里斯州长市|IMP 因佩拉特里斯|IZA 茹伊斯迪福拉|MOC 蒙蒂斯克拉鲁斯|PAV 保罗阿方索|PPB 普鲁登特总统城|RAO 里贝朗普雷图|RIA 圣玛丽亚RIA|ROO 龙多诺波利斯|SJK 圣若泽多斯坎波斯|SJL 圣加布里埃尔|SJP 普雷图河畔圣若泽|VDC 维多利亚VDC|CJZ 卡雅泽拉斯|CLV 卡尔达斯诺瓦斯|GGJ 瓜伊拉|IRZ 圣伊莎贝尔IRZ|JPE 帕拉戈米纳斯|OPP 萨利诺波利斯|SET 塞拉塔利亚达|TGQ 坦加拉达塞拉|TJL 特雷斯拉瓜斯|UNA 乌纳|UVI 乌尼昂达维多利亚|PYT 帕拉卡图
APO 阿帕尔塔多|BUN 布埃纳文图拉|CUC 库库塔|EJA 巴兰卡韦梅哈|PVA 普罗维登西亚|SJE 圣何塞SJE|SVI 圣维森特SVI|VVC 比亚维森西奥|CAJ 卡奈马|CZE 科罗|SNV 圣埃伦娜德瓦伊伦|SVZ 圣安东尼奥SVZ|VIG 埃尔比希亚|VLV 巴莱拉|ICC 科切岛
AXP 斯普林波因特|MYG 马亚瓜纳|MZO 曼萨尼约MZO|TND 特立尼达TND|DOM 多米尼克|BRX 巴拉奥纳|POP 普拉塔港|CRU 卡里亚库岛|BBR 巴斯特尔BBR|DSD 拉代西拉德岛|SFC 圣弗朗索瓦|KTP 金斯敦KTP|OCJ 奥乔里奥斯|CYB 开曼布拉克|SFG 圣马丁SFG|XSC 南凯科斯岛|MQS 马斯蒂克岛|VIJ 维尔京戈尔达岛|STX 圣克罗伊岛|RER 雷塔卢莱乌|AAZ 克萨尔特南戈|TGU 特古西加尔巴|PUZ 卡贝萨斯港|RNI 马伊斯群岛|BLB 巴拿马城BLB|PAC 巴拿马城PAC|BOC 博卡斯德尔托罗
CPE 坎佩切|CSW 卡波圣卢卡斯|DGO 杜兰戈DGO|GYM 瓜伊马斯|IZT 伊斯特佩克|MAM 马塔莫罗斯|PDS 彼德拉斯内格拉斯|PXM 埃斯孔迪多港|SLP 圣路易斯波托西|TGZ 图斯特拉古铁雷斯|ZLO 曼萨尼约|GUB 格雷罗内格罗|PPE 佩尼亚斯科港|FSP 圣皮埃尔FSP|MQC 密克隆
YAG 弗朗西斯堡|YCG 卡斯尔加|YCM 圣凯瑟琳斯|YDN 多芬|YFC 弗雷德里克顿|YFS 辛普森堡|YGR 马格达伦群岛|YHU 蒙特利尔YHU|YIV 艾兰湖|YLL 劳埃德明斯特|YMX 蒙特利尔YMX|YPA 艾伯特王子城|YPE 皮斯里弗|YPL 皮克尔莱克|YPR 鲁珀特王子港|YPW 鲍威尔里弗|YPZ 伯恩斯湖|YQH 沃森莱克|YQZ 克内尔|YRO 渥太华YRO|YSF 斯托尼拉皮兹|YUX 霍尔比奇|YUY 鲁安诺兰达|YWL 威廉斯莱克|YXC 克兰布鲁克|YYE 纳尔逊堡|YZU 怀特科特
YGL 拉格朗德|YGV 阿夫尔圣皮埃尔|YBY 邦尼维尔|YVC 拉龙日|YGW 库朱瓦拉皮克|YNA 纳塔什昆|YPN 默尼耶港|YPX 普维尔尼图克|YQD 帕斯|YYL 林莱克|ZMT 马塞特|ZSJ 桑迪莱克|YQN 纳基纳|ZBF 巴瑟斯特ZBF|YAB 北极湾|YAT 阿塔瓦皮斯卡特|YCO 库格卢克图克|YCY 克莱德里弗|YDP 内恩|YEK 阿维亚特|YFA 奥尔巴尼堡|YFO 弗林弗伦|YGH 好望堡|YGT 伊格卢利克|YGZ 格里斯菲奥德|YHI 乌鲁哈克托克|YHO 霍普代尔|YKU 奇萨西比
YLC 金米鲁特|YMN 马克科维克|YNE 挪威豪斯|YPC 保拉图克|YPH 伊努朱阿克|YOH 牛津豪斯|YRF 卡特赖特|YSK 萨尼基卢阿克|YTE 多塞特角|YTL 大特劳特湖|YVM 基基克塔尤阿克|YXP 庞纳唐|YYH 塔洛约克|YZZ 特雷尔|ZFM 麦克弗森堡|ZWL 沃拉斯顿莱克|YGO 戈兹莱克|YBT 布罗谢|YER 塞文堡|YFH 霍普堡|YMP 麦克尼尔港|YAL 阿勒特贝|YDL 迪斯莱克|YCK 科尔维尔莱克|YHA 霍普辛普森港|YCR 克罗斯莱克|YRG 里戈莱特|YNC 韦明吉|YSO 波斯特维尔|ILF 伊尔福德
ABY 奥尔巴尼ABY|ACK 楠塔基特|AEX 亚历山德里亚|AGS 奥古斯塔|AUG 奥古斯塔AUG|AKP 阿纳克图沃克帕斯|AVP 威尔克斯巴里|BED 贝德福德|BFF 斯科茨布拉夫|BFL 贝克斯菲尔德|BRW 乌特恰维克|BTI 巴特岛|CAE 哥伦比亚|COU 哥伦比亚COU|CCR 康科德CCR|CDV 科尔多瓦CDV|CKB 克拉克斯堡|CLD 卡尔斯巴德|CNM 卡尔斯巴德CNM|CLL 大学城|CMI 尚佩恩|CRP 科珀斯克里斯蒂|CRW 查尔斯顿CRW|CVN 克洛维斯|DOV 多佛|EWB 新贝德福德|EWN 新伯尔尼|FAY 费耶特维尔FAY|FLG 弗拉格斯塔夫|FTW 沃思堡
GCN 大峡谷|GGG 朗维尤|GGW 格拉斯哥GGW|GJT 大章克申|GRK 基林|HHH 希尔顿黑德岛|HPN 怀特普莱恩斯|HRO 哈里森|HVN 纽黑文|IAG 尼亚加拉瀑布城|IDA 爱达荷福尔斯|ILG 威尔明顿ILG|JMS 詹姆斯敦|LRU 拉斯克鲁塞斯|LUK 辛辛那提LUK|MGC 密歇根城|MHT 曼彻斯特MHT|MRI 安克雷奇MRI|MSL 马斯尔肖尔斯|MSS 马塞纳|MWA 马里恩|OAJ 杰克逊维尔OAJ|OGD 奥格登|OLF 沃尔夫波因特|OTH 北本德|PDK 亚特兰大PDK|PGD 蓬塔戈尔达|PGV 格林维尔PGV|PQI 普雷斯克艾尔|SBP 圣路易斯奥比斯波
SCE 斯泰特科利奇|SGU 圣乔治SGU|STG 圣乔治STG|SMX 圣玛丽亚SMX|SNP 圣保罗岛|SPI 斯普林菲尔德|SPS 威奇托福尔斯|STC 圣克劳德|TIW 塔科马|TVF 锡夫里弗福尔斯|TXK 特克萨卡纳|UNK 尤纳拉克利特|UST 圣奥古斯丁|WKK 阿莱克纳吉克|YUM 尤马|SMN 萨蒙|HCR 霍利克罗斯|LUR 利斯本角|PIZ 波因特莱|ATT 亚特毛特卢阿克|HPB 胡珀贝|KAL 卡尔塔格|KEB 楠瓦勒克|KGX 格雷灵|KNW 新斯图亚霍克|KTS 布瑞维格米申|KVC 金科夫|KVL 基瓦利纳|KWK 奎吉林戈克
LMA 明丘米纳湖|MLL 马歇尔|MVY 玛莎葡萄园|PIP 派勒特波因特|PKA 纳帕斯克阿克|PTA 阿尔斯沃思港|SMK 圣迈克尔|SOV 塞尔多维亚|VAK 切瓦克|WTK 诺阿塔克|WTL 图恩图图里亚克
"""


_STRIP = ("大都会区", "都会区", "大都会", "国际机场", "機場", "机场", "市", "府", "省", "县", "区")


def _short(name):
    """维基数据里的名字整理成屏幕上放得下的短名: 繁转简, 去掉"市""省""机场"这类尾巴, 最多 5 个字。"""
    name = _cc.convert(name or "").replace("·", "").replace("－", "").replace("-", "").strip()
    for _ in range(2):
        for t in _STRIP:
            if name.endswith(t) and len(name) > len(t) + 1:
                name = name[: -len(t)]
    if name.endswith("都") and len(name) == 3:  # 东京都 -> 东京
        name = name[:2]
    ok = name and len(name) <= 5 and all("\u4e00" <= ch <= "\u9fff" for ch in name)
    return name if ok else ""


def hand_names(extra=False):
    """手写表: 三字码 -> 中文名。同城多机场的叫法(东京成田/东京羽田、北京/北京大兴)在这里定。extra: 连 ZH_ONLY 一起"""
    out = {}
    for item in (AIRPORTS + (ZH_ONLY if extra else "")).replace("\n", "|").split("|"):
        item = item.strip()
        if item:
            code, name = item.split(None, 1)
            out[code] = name
    return out


_FOLD = str.maketrans({"ł": "l", "Ł": "L", "ø": "o", "Ø": "O", "đ": "d", "Đ": "D", "ð": "d", "þ": "th",
                       "æ": "ae", "Æ": "Ae", "œ": "oe", "ß": "ss", "ı": "i"})


def fold(t):
    """São Paulo -> Sao Paulo, Łódź -> Lodz: 屏幕的英文字库只有 ASCII"""
    t = unicodedata.normalize("NFKD", (t or "").translate(_FOLD))
    return "".join(ch for ch in t if not unicodedata.combining(ch)).encode("ascii", "ignore").decode()


def _ourairports():
    """机场数据库(OurAirports): 三字码 -> (所在地, 机场名, 关键词)"""
    out = {}
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets", "ourairports", "airports.csv")
    if os.path.exists(path):
        for r in csv.DictReader(open(path, encoding="utf-8")):
            code = (r["iata_code"] or "").strip().upper()
            if len(code) == 3 and code not in out:
                out[code] = (r["municipality"] or "", r["name"] or "", r["keywords"] or "")
    return out


def _wiki():
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets", "wikidata", "zh_names.json")
    return json.load(open(path, encoding="utf-8")) if os.path.exists(path) else {}


def city_pick():
    """三字码 -> 维基数据里通过校验的服务城市 {zh, en, th}。
    维基数据的"服务城市"很乱(贝伦机场挂成了"葡式蛋挞", 长滩岛机场挂成了美国的 Long Beach),
    所以只认英文名出现在机场数据库的所在地/机场名里的那个; 一个都对不上就不用。"""
    ap, out = _ourairports(), {}
    for code, e in _wiki().items():
        muni, name, kw = ap.get(code, ("", "", ""))
        hay = fold(" ".join((muni, name, kw))).lower()
        fm = fold(muni.split("(")[0].split(",")[0]).strip().lower()
        best, score = None, None
        for c in e.get("cities", []):
            en = fold(c.get("en", "").split("(")[0].split(",")[0]).strip().lower()
            if not en:
                continue
            # 和所在地一致的最好; 其次出现在机场名里的(越靠前越好: Minneapolis-Saint Paul 取 Minneapolis)
            if en == fm or (len(fm) > 2 and en.startswith(fm)):
                sc = (0, 0)
            elif en in hay:
                sc = (1, hay.find(en))
            else:
                continue
            sc = sc + (0 if c.get("zh") else 1,)
            if score is None or sc < score:
                best, score = c, sc
        if best:
            out[code] = best
    return out


def all_names(extra=True):
    """三字码 -> 中文短名。手写表优先; 其余用通过校验的服务城市的中文名, 没有就用机场自己的中文名。
    城市名和别的机场撞了(比如墨尔本旁边的阿瓦隆机场也叫"墨尔本"), 改用机场自己的名字("阿瓦隆")。"""
    hand = hand_names(extra)
    wiki, pick = _wiki(), city_pick()
    by_city = {code: _short((pick.get(code) or {}).get("zh")) for code in wiki if code not in hand}
    by_ap = {code: _short(v.get("ap")) for code, v in wiki.items() if code not in hand}
    count = {}
    for n in list(by_city.values()) + list(hand.values()):
        if n:
            count[n] = count.get(n, 0) + 1
    names = {}
    for code in by_city:
        n = by_city[code] or by_ap[code]   # 城市名放不下就用机场名
        if n and count.get(n, 0) > 1:
            ap = by_ap[code]
            if ap and ap != n:
                n = ap                     # 阿瓦隆
            elif len(n) <= 3:
                n = n + code               # 伦敦STN: 机场名太长放不下, 就城市名带三字码
            else:
                n = ""                     # 实在放不下: 不给中文名, 屏幕上显示英文
        if n:
            names[code] = n
    names.update(hand)
    return names


# 屏幕界面的英文、泰文版 (中文在 STRINGS 里)。切换语种时整屏的字都跟着换。
# 泰文用 TIS-620 单字节编码(屏幕的泰文字库按它查), 只有 TFT 彩屏能显示, 串口屏用英文代替。
TR = {
    "S_DEP": ("Departures", "ขาออก"),
    "S_ARR": ("Arrivals", "ขาเข้า"),
    "S_C_TIME": ("Time", "เวลา"),
    "S_C_FLIGHT": ("Flight", "เที่ยวบิน"),
    "S_C_DEST": ("To", "ปลายทาง"),
    "S_C_ORIG": ("From", "ต้นทาง"),
    "S_C_STATUS": ("Status", "สถานะ"),
    "S_ST_SCHED": ("Scheduled", "ตามกำหนด"),
    "S_ST_BOARD": ("Boarding", "ขึ้นเครื่อง"),
    "S_ST_DEPARTED": ("Departed", "ออกแล้ว"),
    "S_ST_ARRIVED": ("Landed", "ถึงแล้ว"),
    "S_ST_DELAY": ("Delayed", "ล่าช้า"),
    "S_ST_EST": ("Est", "คาดว่า"),
    "S_ST_CANCEL": ("Cancelled", "ยกเลิก"),
    "S_ST_UNKNOWN": ("--", "--"),
    "S_UPDATED": ("Updated", "อัปเดต"),
    "S_STALE": ("Stale", "ข้อมูลเก่า"),
    "S_WK0": ("Sun", "อา."), "S_WK1": ("Mon", "จ."), "S_WK2": ("Tue", "อ."), "S_WK3": ("Wed", "พ."),
    "S_WK4": ("Thu", "พฤ."), "S_WK5": ("Fri", "ศ."), "S_WK6": ("Sat", "ส."),
    "S_NOFLIGHT": ("No flights", "ไม่มีเที่ยวบิน"),
    "S_W_NOWIFI": ("WiFi not set up", "ยังไม่ได้ตั้งค่า WiFi"),
    "S_W_CONN": ("Connecting WiFi", "กำลังเชื่อมต่อ WiFi"),
    "S_W_FETCH": ("Loading flights", "กำลังโหลดเที่ยวบิน"),
    "S_W_QUOTA": ("Quota used up", "โควตาหมดแล้ว"),
    "S_W_QUOTA2": ("Will resume later", "จะกลับมาเองภายหลัง"),
    "S_W_AP": ("Join this WiFi on your phone", "ใช้มือถือเชื่อมต่อ WiFi นี้"),
    "S_W_AP2": ("then open 192.168.4.1", "แล้วเปิด 192.168.4.1"),
    "S_W_NOKEY": ("No data source key", "ยังไม่มีคีย์แหล่งข้อมูล"),
    "S_W_NOKEY2": ("Add it on the setup page", "ใส่ในหน้าตั้งค่า"),
    "S_W_NET": ("No network, retrying", "ไม่มีเครือข่าย กำลังลองใหม่"),
    "S_W_HTTP": ("Source error, retrying", "แหล่งข้อมูลขัดข้อง กำลังลองใหม่"),
    "S_W_HTTP2": ("(API quota used up? Check account)", "(โควตา API อาจหมด โปรดตรวจสอบบัญชี)"),
    "S_W_NOFL": ("No flights right now", "ยังไม่มีเที่ยวบิน"),
    "S_W_TAP": ("Tap screen for settings", "แตะหน้าจอเพื่อตั้งค่า"),
    "S_W_TAP_APT": ("Tap screen to change airport", "แตะหน้าจอเพื่อเปลี่ยนสนามบิน"),
    # 登机口版
    "S_G_EST": ("Estimated", "คาดว่าออก"),
    "S_G_SCHED": ("Scheduled", "กำหนดออก"),
    "S_G_EST_A": ("Estimated", "คาดว่าถึง"),
    "S_G_SCHED_A": ("Scheduled", "กำหนดถึง"),
    "S_G_DELAY": ("Delayed", "ล่าช้า"),
    "S_G_BOARD": ("Boarding", "ขึ้นเครื่อง"),
    "S_G_CANCEL": ("Cancelled", "ยกเลิก"),
    "S_G_NEXT": ("Next", "ถัดไป"),
    "S_G_WELCOME": ("Welcome to ", "ยินดีต้อนรับสู่"),
    "S_G_GATE": ("Gate", "ประตูขึ้นเครื่อง"),
    "S_G_OPEN": ("Then open in browser", "แล้วเปิดในเบราว์เซอร์"),
}


# 日文界面文字(只有彩屏固件有)。假名和日本汉字 GBK 里都有, 和中文一样按 GBK 存、用同一个字库。
JA = {
    "S_JICHANG": "空港", "S_DEP": "出発", "S_ARR": "到着",
    "S_C_TIME": "時刻", "S_C_FLIGHT": "便名", "S_C_DEST": "行先", "S_C_ORIG": "出発地", "S_C_STATUS": "状況",
    "S_ST_SCHED": "定刻", "S_ST_BOARD": "搭乗中", "S_ST_DEPARTED": "出発済", "S_ST_ARRIVED": "到着済",
    "S_ST_DELAY": "遅延", "S_ST_EST": "見込", "S_ST_CANCEL": "欠航", "S_ST_UNKNOWN": "--",
    "S_UPDATED": "更新", "S_STALE": "更新遅れ",
    "S_WK0": "日曜", "S_WK1": "月曜", "S_WK2": "火曜", "S_WK3": "水曜", "S_WK4": "木曜", "S_WK5": "金曜", "S_WK6": "土曜",
    "S_NOFLIGHT": "フライトなし",
    "S_W_NOWIFI": "WiFi が未設定です",
    "S_W_CONN": "WiFi に接続中",
    "S_W_FETCH": "フライト情報を取得中",
    "S_W_QUOTA": "利用上限に達しました",
    "S_W_QUOTA2": "しばらくすると自動で再開します",
    "S_W_AP": "スマホをこの WiFi に接続",
    "S_W_AP2": "192.168.4.1 を開く",
    "S_W_NOKEY": "API キーが未設定です",
    "S_W_NOKEY2": "設定ページで入力してください",
    "S_W_NET": "ネット接続なし 再試行中",
    "S_W_HTTP": "データ取得エラー 再試行中",
    "S_W_HTTP2": "(API上限の可能性 管理画面を確認)",
    "S_W_NOFL": "現在フライトはありません",
    "S_W_TAP": "画面をタップして設定",
    "S_W_TAP_APT": "画面をタップして空港を変更",
    # 登机口版
    "S_G_EST": "出発見込", "S_G_SCHED": "出発予定", "S_G_EST_A": "到着見込", "S_G_SCHED_A": "到着予定", "S_G_DELAY": "遅延", "S_G_BOARD": "搭乗中", "S_G_CANCEL": "欠航",
    "S_G_NEXT": "次の便", "S_G_WELCOME": "へようこそ",
    "S_G_GATE": "搭乗口", "S_G_OPEN": "次にブラウザで開く",
}


def c_bytes(b: bytes) -> str:
    out = []
    for x in b:
        out.append(chr(x) if 0x20 <= x < 0x7F and chr(x) not in '"\\?' else "\\%03o" % x)
    return '"' + "".join(out) + '"'


def c_str(text: str) -> str:
    """GBK 字节 -> C 字符串字面量。非 ASCII 一律用 3 位八进制转义, 不会和后面的字符粘连。"""
    out = []
    for b in text.encode("gbk"):
        if 0x20 <= b < 0x7F and chr(b) not in '"\\?':
            out.append(chr(b))
        else:
            out.append("\\%03o" % b)
    return '"' + "".join(out) + '"'


def names_table():
    """英文/泰文地名表: 板子脱离电脑、自己走 WiFi 取数时用(规则和 host.py 的 place() 一样)。
    数据来自 make_airports.py 生成的 flightboard_host/airports.json。"""
    src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "flightboard_host", "airports.json")
    with open(src, encoding="utf-8") as f:
        rows = json.load(f)

    def ascii_clean(s, n):
        return "".join(ch for ch in str(s or "") if 32 <= ord(ch) < 127 and ch not in ",';\"\\")[:n]

    out = ["", "// 英文 / 泰文(TIS-620) 地名, 按三字码排序。同城多机场已带区分(Tokyo Haneda)。",
           "struct FbName { char iata[4]; const char *en; const char *th; };",
           "static const FbName FB_NAMES[] = {"]
    for r in sorted(rows, key=lambda r: r[0]):
        iata = r[0]
        if len(iata) != 3 or not iata.isalnum():
            continue
        en = ascii_clean(r[7] if len(r) > 7 and r[7] else r[1], 14)
        th = "".join(ch for ch in (r[8] if len(r) > 8 and r[8] else "") if ch not in ",;'")
        thb = th.encode("tis-620", errors="ignore")[:20]
        out.append(f'  {{"{iata}", {c_bytes(en.encode())}, '
                   f'{c_bytes(thb) if thb else "nullptr"}}},')
    out += [
        "};",
        "",
        "#ifdef DISPLAY_TFT",
        "// 日文地名(GBK), 按三字码排序。只有彩屏固件带; 没有日文名的机场显示英文",
        "struct FbJa { char iata[4]; const char *ja; };",
        "static const FbJa FB_JA[] = {"]
    for r in sorted(rows, key=lambda r: r[0]):
        if len(r) > 10 and r[10]:
            out.append(f'  {{"{r[0]}", {c_str(r[10])}}},  // {r[10]}')
    out += [
        "};",
        "static inline const char *fbCityJa(const char *iata) {",
        "  int lo = 0, hi = (int)(sizeof(FB_JA) / sizeof(FB_JA[0])) - 1;",
        "  while (lo <= hi) {",
        "    int mid = (lo + hi) / 2;",
        "    int c = strcmp(iata, FB_JA[mid].iata);",
        "    if (c == 0) return FB_JA[mid].ja;",
        "    if (c < 0) hi = mid - 1; else lo = mid + 1;",
        "  }",
        "  return nullptr;",
        "}",
        "#endif",
        "",
        "// lang: 1 英文 / 2 泰文(没有泰文名就给英文)。查不到返回 nullptr",
        "static inline const char *fbPlace(const char *iata, int lang) {",
        "  int lo = 0, hi = (int)(sizeof(FB_NAMES) / sizeof(FB_NAMES[0])) - 1;",
        "  while (lo <= hi) {",
        "    int mid = (lo + hi) / 2;",
        "    int c = strcmp(iata, FB_NAMES[mid].iata);",
        "    if (c == 0) return lang == 2 && FB_NAMES[mid].th ? FB_NAMES[mid].th : FB_NAMES[mid].en;",
        "    if (c < 0) hi = mid - 1; else lo = mid + 1;",
        "  }",
        "  return nullptr;",
        "}",
        "",
    ]
    return out


def region_table():
    """触摸屏选机场用: 洲 -> 国家 -> 机场。分组同电脑端 countries.json, 国家按机场数排, 机场按规模排。"""
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "flightboard_host")
    groups = json.load(open(os.path.join(here, "countries.json"), encoding="utf-8"))
    apts = json.load(open(os.path.join(here, "airports.json"), encoding="utf-8"))
    by_cc = {}
    for a in apts:
        by_cc.setdefault(a[3], []).append(a)
    order, countries = [], []
    for gi, (_, cs) in enumerate(groups):
        cs = sorted(cs, key=lambda c: -len(by_cc.get(c[0], [])))  # 机场多的国家排前面
        for cc, names in cs:
            lst = sorted(by_cc.get(cc, []), key=lambda a: (a[6], a[7] or a[1]))
            if not lst:
                continue
            countries.append((gi, names["zh"], len(order), len(lst)))
            order += [a[0] for a in lst]
    out = ["", "// 触摸屏选机场: 洲 -> 国家 -> 机场(按规模排)",
           "static const char *const FB_REGION[] = {%s};" % ", ".join(c_str(g["zh"]) for g, _ in groups),
           "#define FB_REGION_N %d" % len(groups),
           "struct FbCountry { uint8_t region; const char *name; uint16_t first, n; };",
           "static const FbCountry FB_COUNTRY[] = {"]
    for gi, zh, first, n in countries:
        out.append("  {%d, %s, %d, %d},  // %s" % (gi, c_str(zh), first, n, zh))
    out += ["};", "#define FB_COUNTRY_N %d" % len(countries), "static const char FB_APT_ORDER[][4] = {"]
    for i in range(0, len(order), 16):
        out.append("  " + ", ".join('"%s"' % c for c in order[i:i + 16]) + ",")
    out += ["};", ""]
    return out


def main():
    for item in (AIRPORTS + ZH_ONLY).replace("\n", "|").split("|"):
        item = item.strip()
        if item:
            iata, name = item.split(None, 1)
            assert len(iata) == 3, item
            assert len(name) <= 8, f"{item}: 最多 8 个字"  # 彩屏放不下会滚动
    seen = {}
    for iata, name in all_names().items():
        try:
            name.encode("gbk")
        except UnicodeEncodeError:
            continue  # GBK 里没有的生僻字, 屏幕显示不了, 退回英文
        seen[iata] = name

    lines = [
        "// 由 tools/make_fb_gbk.py 生成, 不要手改。内容是 GBK 编码(串口屏只认 GBK)。",
        "#pragma once",
        "#include <string.h>",
        "",
    ]
    for k, v in STRINGS.items():
        lines.append(f"static const char {k}[] = {c_str(v)};  // {v}")
    lines += ["", "// 繁体版(S_xxx_T); 和简体一样的直接指过去。用法: Z(S_G_WELCOME)"]
    for k, v in STRINGS.items():
        t = trad(v)
        lines.append(f"static const char {k}_T[] = {c_str(t)};  // {t}" if t != v else f"#define {k}_T {k}")
    lines += ["", "// 日文版(S_xxx_J), 登机口版的 Z() 用"]
    for k in STRINGS:
        if k in JA and (k not in TR or k == "S_NOFLIGHT" or k.startswith("S_G_")):
            lines.append(f"static const char {k}_J[] = {c_str(JA[k])};  // {JA[k]}")
    lines += ["", "// 五种语种: [0] 简体中文(GBK) [1] 英文 [2] 泰文(TIS-620) [3] 繁体中文(GBK) [4] 日文(GBK)。用法: T(S_DEP)"]
    for k, (en, th) in TR.items():
        zh = k if k in STRINGS else c_str(en)
        zht = trad(STRINGS[k]) if k in STRINGS else en
        lines.append(f"static const char *const {k}_L[5] = {{{zh}, {c_bytes(en.encode())}, "
                     f"{c_bytes(th.encode('tis-620'))}, {c_str(zht)}, {c_str(JA[k])}}};  // {en} / {th} / {zht} / {JA[k]}")
    lines += ["", "// name 简体, tname 繁体(和简体一样就是 nullptr)",
              "struct FbAirport { char iata[4]; const char *name; const char *tname; };",
              "static const FbAirport FB_AIRPORTS[] = {"]
    for iata in sorted(seen):
        t = trad_place(seen[iata])
        if t == seen[iata]:
            lines.append(f'  {{"{iata}", {c_str(seen[iata])}, nullptr}},  // {seen[iata]}')
        else:
            lines.append(f'  {{"{iata}", {c_str(seen[iata])}, {c_str(t)}}},  // {seen[iata]} {t}')
    lines += [
        "};",
        "",
        "// 查不到返回 nullptr, 调用方退回英文城市名。trad: 要繁体",
        "static inline const char *fbCityGbk(const char *iata, bool trad = false) {",
        "  int lo = 0, hi = (int)(sizeof(FB_AIRPORTS) / sizeof(FB_AIRPORTS[0])) - 1;",
        "  while (lo <= hi) {",
        "    int mid = (lo + hi) / 2;",
        "    int c = strcmp(iata, FB_AIRPORTS[mid].iata);",
        "    if (c == 0) return trad && FB_AIRPORTS[mid].tname ? FB_AIRPORTS[mid].tname : FB_AIRPORTS[mid].name;",
        "    if (c < 0) hi = mid - 1; else lo = mid + 1;",
        "  }",
        "  return nullptr;",
        "}",
        "",
    ]
    lines += names_table()
    lines += region_table()
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "include", "fb_gbk.h")
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print(f"wrote {os.path.normpath(path)}: {len(STRINGS)} strings, {len(seen)} airports")


if __name__ == "__main__":
    main()
