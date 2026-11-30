<div align="center">

<img src="docs/images/aura-banner.png" alt="AURA banner" width="880" />

# AURA

**Nền tảng AI VTuber mã nguồn mở - biết nói, biết hát, biết nhớ, và tự điều hành đội ngũ 20 agent.**

*[English version](README.md)*

[![CI](https://github.com/victoryvpsvn-star/terax-ai/actions/workflows/ci.yml/badge.svg)](https://github.com/victoryvpsvn-star/terax-ai/actions/workflows/ci.yml)
![License](https://img.shields.io/badge/license-MIT-8b5cf6.svg)
![Python](https://img.shields.io/badge/python-3.10%2B-22d3ee.svg)
![Agents](https://img.shields.io/badge/agents-20-ec4899.svg)
![Personas](https://img.shields.io/badge/models-12-fbbf24.svg)

</div>

---

## AURA là gì

AURA là một AI VTuber lấy cảm hứng từ Neuro-sama: một idol hologram có đội ngũ
đúng **20 agent** lập kế hoạch, trò chuyện, đọc cảm xúc, ghi nhớ, sáng tác và
hát - mỗi nhiệm vụ được **tự phân công** theo điểm năng lực, không có routing
cứng nào cả. Dự án kèm theo **12 model persona**, bộ synth nói chuyện offline,
bộ synth hát offline xuất ra file WAV thật, và dashboard neon hologram đẹp mắt.
Demo chạy được **không cần bất kỳ API key nào**; khi muốn nâng cấp thì cắm LLM
OpenAI-compatible, edge-tts hoặc API hát kiểu Suno vào qua `.env`.

| | |
|---|---|
| ![Chân dung AURA](docs/images/aura-portrait.png) | ![AURA đang hát](docs/images/aura-singing.png) |

## Ảnh chụp thật

| Show Trực Tiếp | Phòng Thu Hát | Đội Ngũ 20 Agent |
|----------------|----------------|------------------|
| ![Live](docs/images/screenshot-live.png) | ![Studio](docs/images/screenshot-studio.png) | ![Crew](docs/images/screenshot-crew.png) |

## Tính năng

- **20 agent tự phân công việc** - Director lập kế hoạch; Moderator, Memory,
  Emotion, Lyrics, Composer, Singer, Animator, Reviewer... tự nhận nhiệm vụ
  theo điểm năng lực, xem trực tiếp trên dashboard.
- **Biết nói** - synth "animalese" offline theo cao độ giọng của từng persona,
  có sẵn adapter giọng thật edge-tts.
- **Biết hát** - agent viết lời, agent sáng tác và bộ synth giọng hát xuất ra
  file WAV thật với tông nguyên âm, vibrato và hợp âm.
- **12 model persona** - từ Nova con gremlin chơi game đến Seraphine ca sĩ
  opera; mỗi model có giọng, phong cách và màu sắc riêng.
- **Biết nhớ** - bộ nhớ dài hạn SQLite với recall theo từ khóa; tự ghi tên,
  sở thích và các cuộc trò chuyện cũ.
- **Song ngữ** - giao diện và tài liệu Anh + Việt; lời nhạc có bản tiếng Việt.
- **Quan sát được** - mỗi nhiệm vụ phát event; WebSocket điều hành thẻ agent,
  tiến trình (trace) và lip-sync theo thời gian thực.
- **Demo không cấu hình, sẵn sàng nâng cấp** - offline mặc định; LLM, edge-tts,
  Suno cắm vào qua `.env` hoặc tab Settings.

## Chạy nhanh

```bash
git clone https://github.com/victoryvpsvn-star/terax-ai.git
cd terax-ai
pip install -r requirements.txt
python -m aura serve
```

Mở **http://localhost:8000** - show trực tiếp bắt đầu ngay. Không cần key,
không cần tải thêm gì, không cần build.

Dùng Docker:

```bash
docker compose up -d        # rồi mở http://localhost:8000
```

## Dòng lệnh CLI

```bash
python -m aura selftest                          # show đầy đủ 20 agent kèm kiểm tra
python -m aura chat --persona nova               # trò chuyện trong terminal
python -m aura sing --theme "đêm phố neon" --mood epic --out demo.wav
python -m aura agents                            # in danh sách đội ngũ
```

## Đội ngũ 20 agent

| # | Agent | Task | Nhiệm vụ |
|---|-------|------|----------|
| 1 | Director | `plan` | Lập kế hoạch show, phân công từng bước |
| 2 | Chat | `chat` | Trò chuyện chính qua LLM provider |
| 3 | Persona | `stylize` | Giữ mọi câu trả lời đúng nhân cách |
| 4 | Emotion | `feel` | Đọc cảm xúc EN/VI kèm độ mạnh |
| 5 | Memory | `remember` `recall` | Bộ nhớ dài hạn SQLite |
| 6 | Moderator | `moderate` | Che từ ngữ không an toàn |
| 7 | Translator | `translate` | Cầu thủ EN/VI |
| 8 | Researcher | `research` | Cơ sở kiến thức cục bộ |
| 9 | Listener | `listen` | ASR passthrough + hook Whisper |
| 10 | Lyrics | `write_lyrics` | Viết lời nhạc EN/VI |
| 11 | Composer | `compose` | Tông, nhịp, nốt nhạc, hợp âm |
| 12 | Singer | `sing` | Synth giọng hát offline |
| 13 | Voice | `speak` | Tổng hợp giọng nói |
| 14 | Animator | `animate` | Biểu cảm, sắc màu, aura |
| 15 | Motion | `motion` | Bounce, sway, cử chỉ |
| 16 | Scheduler | `schedule` | Lịch stream |
| 17 | Analytics | `analytics` | Báo cáo hoạt động |
| 18 | Coder | `plugin` | Sinh template plugin mới |
| 19 | Reviewer | `review` | Cổng kiểm tra chất lượng |
| 20 | Tester | `selfcheck` | Tự chẩn đoán hệ thống |

Chi tiết tại [docs/agents.md](docs/agents.md).

## Một bài hát được tạo ra thế nào

```mermaid
flowchart LR
    A[Chủ đề của bạn] --> B[Agent Lyrics]
    B --> C[Agent Composer]
    C --> D[Agent Singer]
    D --> E[WAV thật]
    B --> F[Agent Reviewer]
    D --> F
```

Composer chuyển mood thành gam và nhịp (happy = A major pentatonic 126 bpm,
epic = E minor 104 bpm...), Singer hát từng âm tiết bằng hoà thuận như hình
nguyên âm kèm vibrato trên nền hợp âm, Reviewer chấm điểm kết quả. Đọc sâu hơn:
[docs/singing.md](docs/singing.md).

## Hướng dẫn dashboard

| Tab | Làm được gì |
|-----|-------------|
| Live | Trò chuyện với bất kỳ persona nào; vòng avatar đổi màu theo cảm xúc, sóng audio theo giọng nói; tiến trình agent hiện dưới mỗi câu trả lời. |
| Studio | Nhập chủ đề, mood, nhịp -> lời nhạc, giai điệu và file WAV thật để nghe và tải về; các chip pipeline sáng lần lượt từng agent. |
| Crew | 20 agent trực tiếp: trạng thái, khối lượng việc và nhiệm vụ hiện tại qua WebSocket. |
| Memory | Dạy AURA thông tin và xem bộ nhớ dài hạn. |
| Settings | Đổi nhà cung cấp LLM/TTS ngay tại chỗ; key chỉ nằm trong RAM, không lưu file. |

## Cấu hình

Copy `.env.example` thành `.env`:

| Biến | Mặc định | Ý nghĩa |
|------|----------|---------|
| `AURA_DATA_DIR` | `~/.aura` | Nơi lưu bộ nhớ + audio sinh ra |
| `AURA_LLM_PROVIDER` | `offline` | `offline` hoặc `openai` (endpoint OpenAI-compatible nào cũng được) |
| `AURA_LLM_BASE_URL` | `https://api.openai.com/v1` | Ollama / LM Studio / vLLM đều dùng được |
| `AURA_LLM_MODEL` | `gpt-4o-mini` | Tên model |
| `AURA_LLM_API_KEY` | - | Chỉ cần khi dùng `openai` |
| `AURA_TTS_PROVIDER` | `offline` | `offline` (animalese) hoặc `edge` (cần `pip install edge-tts`) |
| `AURA_SING_PROVIDER` | `offline` | `offline` (synth) hoặc `suno` (API kiểu Suno của bạn) |

Mọi thứ cũng đổi được ngay tại chỗ qua tab Settings hoặc `POST /api/config`.

## API

REST + WebSocket - tài liệu đầy đủ tại [docs/api.md](docs/api.md):

```bash
curl -s -X POST localhost:8000/api/chat \
  -H 'Content-Type: application/json' \
  -d '{"text": "Xin chào AURA! Bạn là ai?", "persona_id": "nova"}'
```

## Cấu trúc dự án

```
aura/            lõi (bus, memory, orchestrator, personas) + 20 agent + providers + FastAPI server
dashboard/       UI neon hologram không cần build (HTML/CSS/JS)
docs/            kiến trúc, agent, singing, personas, api + art nhân vật
tests/           60+ test: bus, memory, agent, provider, API, show end-to-end
scripts/         trình chạy selftest
.github/         CI (pytest + selftest trên 3.10/3.11/3.12)
```

## Kiểm thử

```bash
pytest -q                    # 60+ test
python -m aura selftest      # show sống 20 agent: 6 check + chat + bài hát
```

CI chứa cả hai lệnh trên mỗi push và pull request.

## Roadmap

- [ ] Render model Live2D / VRM trên sân khấu
- [ ] Whisper ASR mặc định cho agent Listener
- [ ] Adapter hát DiffSinger / RVC
- [ ] Đọc chat Twitch / YouTube và overlay TTS
- [ ] Thêm model persona và art riêng cho từng model

## Đóng góp

PR luôn được chào đón - xem [CONTRIBUTING.md](CONTRIBUTING.md). Giữ demo chạy
offline trước và mỗi agent mới đều phải có test.

## License

[MIT](LICENSE) - tự do sử dụng, sửa đổi và chia sẻ. AURA là dự án mở nguyên
bản lấy cảm hứng từ phong trào AI VTuber; không liên kết với bất kỳ VTuber
thương mại nào.
