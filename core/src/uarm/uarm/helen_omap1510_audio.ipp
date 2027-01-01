// DSP/BIOS Bridge uses byte offsets in ARM shared memory. Wide control values
// are sent high halfword first, with little-endian bytes in each halfword.
struct OmapDsp {
    static constexpr auto cpuHz = HelenOmap1510::cpuHz;
    static constexpr unsigned outputRate = 44100;
    static constexpr uint32_t sampleArea = 0x80000;
    static constexpr unsigned sampleBytes = 0x80000;
    static constexpr unsigned heapHeader = 0x184, blockHeader = 12;
    static constexpr unsigned maxSizeClasses = 17;
    static constexpr unsigned messageHeader = 8, messageSize = 16;
    static constexpr uint16_t captureFrames = 512;

    struct Stream {
        uint32_t rate = 44100, channels = 1, volume = 0x3fff;
        uint16_t channel = 0;
        bool running = false;
    };
    struct Playback {
        Stream stream{};
        uint32_t offset = 0, size = 0, rendered = 0;
        uint64_t requestAt = 0;
    };
    struct Reply {
        std::array<uint16_t, 8> words{};
        uint16_t count = 0;
    };

    // Where one DSP image and its Bridge keep things in shared memory.
    struct Layout {
        uint32_t shared;  // Offset in SDRAM.
        unsigned channelInput, channelOutput, messageInput, messageOutput, messageSlots;
        uint16_t doorbell;
        // The RMS functions that make a node, and those that only return a status.
        std::array<uint32_t, 2> create;
        std::array<uint32_t, 10> status;
        // The function that makes the node every audio setting goes to.
        uint32_t deviceNode;
        // The audio nodes are Palm's.
        bool palmAudio;
    };
    static constexpr Layout palm{0xf00000, 24, 0xff84, 0x1fef0, 0x1ff78, 8, 1, {0x1693c, 0x2593c},
        {0x16df9, 0x25df9, 0x16c4a, 0x25c4a, 0x16eb7, 0x25eb7, 0x16886, 0x25886, 0x168a5, 0x258a5}, 0, true};
    // Execute, delete, write memory, configure, priority and copy.
    static constexpr Layout helen{0x10, 0x298, 0x1004c, 0x1fe00, 0x1fef8, 15, 0x800, {0x2b460c},
        {0x2b6020, 0x2b5018, 0x2b58f0, 0x2b6e20, 0x2b68ec, 0x2b6a10}, 0x2ab020, false};
    // The 9300i DSP image moves the RMS routines and the audio device node.
    static constexpr Layout helen9300i = [] {
        auto layout = helen;
        layout.create = {0x2b458c};
        layout.status = {0x2b5fa0, 0x2b4f98, 0x2b5870, 0x2b6da0, 0x2b686c, 0x2b6990};
        layout.deviceNode = 0x2aaf6c;
        return layout;
    }();

    const Layout& layout;
    // Nokia's sound tasks. Null on the Palm boards.
    NokiaDsp* const sound;
    AudioQueue* queue = nullptr;
    AudioInputSource input{};
    bool microphoneFenced = false;
    std::array<Reply, 16> replies{};
    Stream capture{};
    std::array<Playback, 16> playback{};
    uint32_t nodeCount = 0, deviceNode = 0;
    bool ready = false, asleep = false, irq = false;
    uint32_t playPhase = 0;
    uint64_t nextRequest = UINT64_MAX;
    uint64_t playAt = 0, captureAt = 0;
    uint32_t toneFrames = 0, tonePhase = 0, toneFrequency = 0, toneVolume = 0;

    explicit OmapDsp(const Layout& layout, NokiaDsp* sound = nullptr) : layout(layout), sound(sound) {}

    void startTone(uint32_t frequency, uint32_t amplitude, uint32_t duration, uint64_t now) {
        if (!frequency || frequency >= outputRate / 2 || !amplitude || amplitude > 64) return;
        toneFrames = uint64_t(duration) * outputRate / 1000;
        toneFrequency = frequency;
        toneVolume = amplitude * 128;
        tonePhase = 0;
        if (toneFrames && !playAt) playAt = now + cpuHz / outputRate;
    }

    static uint16_t get(const uint8_t* p, unsigned offset) {
        return p[offset] | uint16_t(p[offset + 1]) << 8;
    }
    static uint32_t wide(const uint8_t* p, unsigned offset) {
        return uint32_t(get(p, offset)) << 16 | get(p, offset + 2);
    }
    static void put(uint8_t* p, unsigned offset, uint16_t value) {
        p[offset] = value;
        p[offset + 1] = value >> 8;
    }

    static void putWide(uint8_t* p, unsigned offset, uint32_t value) {
        put(p, offset, value >> 16);
        put(p, offset + 2, value);
    }

    static bool blockFits(unsigned offset, unsigned bytes) {
        return offset >= heapHeader && offset <= sampleBytes && bytes <= sampleBytes - offset;
    }

    // Palm's shared heap keeps a doubly linked free list for each size class.
    // The offsets are relative to the list. Leave a list alone while the ARM holds its lock.
    static bool recycle(uint8_t* shared, unsigned offset) {
        auto* heap = shared + sampleArea;
        if (offset < blockHeader || !blockFits(offset - blockHeader, blockHeader)) return true;
        auto* block = heap + offset - blockHeader;
        const unsigned sizeClass = get(block, 8);
        if (sizeClass >= std::min<unsigned>(get(heap, 0), maxSizeClasses)) return true;
        const unsigned listOffset = 8 + sizeClass * 24;
        auto* list = heap + listOffset;
        if (get(list, 0)) return false;

        if (offset - blockHeader <= listOffset) return true;
        const unsigned relative = offset - blockHeader - listOffset;
        const unsigned tail = wide(list, 12);
        const unsigned count = get(list, 16);
        if ((count && (!tail || tail > sampleBytes - listOffset ||
                       !blockFits(listOffset + tail, blockHeader) || tail == relative ||
                       wide(list + tail, 0))) || count == UINT16_MAX)
            return true;
        putWide(block, 0, 0);
        putWide(block, 4, count ? tail : 0);
        if (count) putWide(list + tail, 0, relative);
        else putWide(list, 8, relative);
        putWide(list, 12, relative);
        put(list, 16, count + 1);
        return true;
    }

    static unsigned allocateCapture(uint8_t* shared, unsigned bytes) {
        auto* heap = shared + sampleArea;
        const unsigned classes = std::min<unsigned>(get(heap, 0), maxSizeClasses);
        for (unsigned sizeClass = 0; sizeClass < classes; ++sizeClass) {
            const unsigned listOffset = 8 + sizeClass * 24;
            auto* list = heap + listOffset;
            const unsigned count = get(list, 16);
            if (get(list, 0) || !count || get(heap, listOffset - 4) < bytes) continue;

            const unsigned head = wide(list, 8);
            if (!head || head > sampleBytes - listOffset ||
                !blockFits(listOffset + head, blockHeader + bytes)) continue;
            auto* block = list + head;
            const unsigned next = wide(block, 0);
            if (get(block, 8) != sizeClass ||
                (next && (next > sampleBytes - listOffset || !blockFits(listOffset + next, blockHeader))))
                continue;

            if (next) putWide(list + next, 4, 0);
            else putWide(list, 12, 0);
            putWide(list, 8, next);
            put(list, 16, count - 1);
            return listOffset + head + blockHeader;
        }
        return 0;
    }

    void initialiseMessages(uint8_t* shared) const {
        std::fill_n(shared + layout.messageInput, messageHeader, 0);
        std::fill_n(shared + layout.messageOutput, messageHeader, 0);
        put(shared, layout.messageInput, 1);
        put(shared, layout.messageOutput, 1);
    }

    void exchangeMessages(uint8_t* shared) {
        auto* out = shared + layout.messageOutput;
        const unsigned size = get(out, 4);
        if (get(out, 0) || !size) return;
        auto* in = shared + layout.messageInput;
        // Keep the ARM's message pending until it has read the previous reply.
        if (!get(in, 0)) return;
        unsigned replies = 0;
        for (unsigned i = 0; i < std::min(size, layout.messageSlots); ++i) {
            const auto* message = out + messageHeader + i * messageSize;
            const uint16_t command = get(message, 2);
            // MSGQ dwords are little-endian. RMS_EXIT and RMS_KILLTASK use the
            // same acknowledgement, with the exit status in arg1.
            if (get(message, 0) || (command != 0x8000 && command != 0x1000)) continue;
            auto* response = in + messageHeader + replies++ * messageSize;
            std::fill_n(response, messageSize, 0);
            put(response, 2, 0x4000);
            std::copy_n(message + 12, 4, response + 12);
        }
        if (replies) {
            put(in, 4, replies);
            put(in, 2, 0);
            put(in, 0, 0);
        }
        put(out, 2, 0);
        put(out, 4, 0);
        put(out, 0, 1);
        irq = true;
    }

    // Nokia's tasks answer when they like, so their answers wait in a queue.
    void exchangeSoundMessages(uint8_t* shared, uint64_t now) {
        auto* out = shared + layout.messageOutput;
        const unsigned size = get(out, 4);
        if (!get(out, 0) && size) {
            for (unsigned i = 0; i < std::min(size, layout.messageSlots); ++i)
                soundMessage(out + messageHeader + i * messageSize, now);
            put(out, 2, 0);
            put(out, 4, 0);
            put(out, 0, 1);
            irq = true;
        }
        deliver(shared);
    }

    void soundMessage(const uint8_t* bytes, uint64_t now) {
        constexpr uint32_t killTask = 0x10000000, exit = 0x80000000, exited = 0x40000000, position = 0x21;
        const NokiaDsp::Message message{wide(bytes, 0), wide(bytes, 4), wide(bytes, 8), wide(bytes, 12)};
        if (message.command == exit || message.command == killTask) {
            sound->remove(message.node);
            sound->messages().push_back({exited, 0, 0, message.node});
        } else if (deviceNode && message.node == deviceNode) {
            if (message.command >= killTask) return;
            sound->mixerMessage(message);
            std::array<uint8_t, messageSize> answer;
            answerDevice(bytes, answer.data());
            const uint32_t second = message.command == position ? sound->position(message.first) : wide(answer.data(), 8);
            sound->messages().push_back({message.command, wide(answer.data(), 4), second, message.node});
        } else {
            sound->message(message, now);
        }
    }

    // Sends waiting answers once the ARM has read the last ones.
    void deliver(uint8_t* shared) {
        auto* in = shared + layout.messageInput;
        auto& waiting = sound->messages();
        if (!get(in, 0) || waiting.empty()) return;
        const unsigned count = std::min<size_t>(waiting.size(), layout.messageSlots);
        for (unsigned i = 0; i < count; ++i) {
            auto* bytes = in + messageHeader + i * messageSize;
            const auto& message = waiting.front();
            putWide(bytes, 0, message.command);
            putWide(bytes, 4, message.first);
            putWide(bytes, 8, message.second);
            putWide(bytes, 12, message.node);
            waiting.pop_front();
        }
        put(in, 4, count);
        put(in, 2, 0);
        put(in, 0, 0);
        irq = true;
    }

    // Tells the ARM which channels can take a buffer.
    void updateFreeChannels(uint8_t* shared) {
        const uint16_t before = get(shared, 0), free = sound->freeChannels();
        if (free != before) put(shared, 0, free);
        if (free & ~before) irq = true;
    }

    // True if a tone of the phone's came to its end.
    bool tickSound(uint8_t* shared, uint64_t now, const NokiaDsp::Route& route, NokiaTone* tone,
                   frondRadio::PhoneLine* line, uint32_t callGain) {
        if (now < sound->deadline()) return false;
        sound->setRoute(route);
        const bool ended = sound->tick(now, &input, microphoneFenced, tone, line, callGain);
        if (ready) {
            deliver(shared);
            updateFreeChannels(shared);
            send(shared);
        }
        return ended;
    }

    // The device node repeats a request once it's done. Those that may fail also carry a result, not 0 for success.
    static void answerDevice(const uint8_t* message, uint8_t* response) {
        std::copy_n(message, messageSize, response);
        const unsigned command = get(message, 2);
        if (command == 7 || command == 8) put(response, 6, 1);
        else if (command == 6 || (command >= 0x1e && command <= 0x20) || (command >= 0x22 && command <= 0x25)) {
            put(response, 8, 0);
            put(response, 10, 1);
        }
    }

    void updateRequestDeadline() {
        nextRequest = UINT64_MAX;
        for (const auto& player : playback)
            if (player.requestAt) nextRequest = std::min(nextRequest, player.requestAt);
    }

    void reset(uint8_t* shared, bool release) {
        if (!release) {
            ready = asleep = irq = false;
            replies = {};
            capture = {};
            playback = {};
            nodeCount = deviceNode = playPhase = 0;
            nextRequest = UINT64_MAX;
            playAt = captureAt = 0;
            toneFrames = tonePhase = toneFrequency = toneVolume = 0;
            if (sound) sound->reset();
        } else if (get(shared, 2) == 0xffff) {
            ready = true;
            put(shared, 0, sound ? sound->freeChannels() : 0xffff);
            put(shared, 2, 0);
            initialiseMessages(shared);
        }
    }

    void reply(unsigned channel, const Reply& response) {
        if (channel < replies.size()) replies[channel] = response;
    }

    void send(uint8_t* shared) {
        if (get(shared, 4)) return;
        unsigned available = get(shared, 2);
        while (available) {
            const unsigned channel = __builtin_ctz(available);
            auto& packet = replies[channel];
            if (packet.count) {
                for (unsigned i = 0; i < packet.count; ++i)
                    put(shared, layout.channelInput + i * 2, packet.words[i]);
                put(shared, 6, channel);
                put(shared, 8, packet.count);
                put(shared, 16, 0);
                put(shared, 18, 0);
                put(shared, 4, 1);
                packet.count = 0;
                irq = true;
                return;
            }
            available &= available - 1;
        }
        const unsigned recorded = sound ? sound->readyChannels() & get(shared, 2) : 0;
        if (!recorded) return;
        const unsigned channel = __builtin_ctz(recorded);
        const auto packet = sound->take(channel);
        std::copy(packet.begin(), packet.end(), shared + layout.channelInput);
        put(shared, 6, channel);
        put(shared, 8, packet.size() / 2);
        put(shared, 16, 0);
        put(shared, 18, 0);
        put(shared, 4, 1);
        irq = true;
    }

    void rms(const uint8_t* packet, unsigned bytes) {
        const uint32_t fn = wide(packet, 0);
        const auto in = [fn](const auto& list) { return fn && std::find(list.begin(), list.end(), fn) != list.end(); };
        if (in(layout.create)) {
            if (bytes >= 16) {
                ++nodeCount;
                if (layout.deviceNode && wide(packet, 4) == layout.deviceNode) deviceNode = nodeCount;
                else if (sound) sound->create(nodeCount, packet, bytes);
            }
            reply(1, {{0, 0, uint16_t(nodeCount >> 16), uint16_t(nodeCount)}, 6});
        } else if (in(layout.status)) {
            reply(1, {{0, 0}, 6});
        } else {
            reply(1, {{0x8000, 0x4005}, 6});
        }
    }

    void stopPlayback(uint8_t* shared, Playback& player, uint64_t now) {
        player.stream.running = false;
        player.size = 0;
        if (player.offset && recycle(shared, player.offset)) player.offset = 0;
        player.requestAt = player.offset ? now + cpuHz / 1000 : 0;
        if (replies[player.stream.channel].words[1] == 7)
            replies[player.stream.channel].count = 0;
        updateRequestDeadline();
    }

    void audio(uint8_t* shared, unsigned channel, const uint8_t* packet, unsigned bytes, uint64_t now) {
        if (bytes < 8 || channel >= 15) return;
        const unsigned direction = get(packet, 4);
        if (direction > 1) return;
        auto& player = playback[channel + 1];
        auto& stream = direction ? capture : player.stream;
        const auto command = get(packet, 2);
        const auto tag = get(packet, 6);
        stream.channel = channel + 1;
        switch (command) {
            case 1: {
                if (bytes < 24) break;
                if (!direction) stopPlayback(shared, player, now);
                stream.rate = std::clamp<uint32_t>(get(packet, 12), 4000, 48000);
                stream.channels = get(packet, 10) == 2 ? 2 : 1;
                reply(stream.channel, {{10, 10, uint16_t(direction), tag, 1}, 5});
                break;
            }
            case 2:
                stream.running = false;
                if (direction) captureAt = 0;
                else stopPlayback(shared, player, now);
                reply(stream.channel, {{10, 12, uint16_t(direction), tag}, 5});
                break;
            case 3:
                stream.running = true;
                if (direction) captureAt = now + uint64_t(cpuHz) * captureFrames / stream.rate;
                else if (!player.requestAt) {
                    player.requestAt = now + cpuHz / 1000;
                    updateRequestDeadline();
                }
                break;
            case 4:
                stream.running = false;
                if (direction) captureAt = 0;
                else stopPlayback(shared, player, now);
                break;
            case 6:
                if (!direction && bytes >= 14) {
                    const uint32_t count = get(packet, 8);
                    const uint32_t offset = wide(packet, 10);
                    if (count >= stream.channels * 2 && offset && offset <= sampleBytes && count <= sampleBytes - offset) {
                        player.offset = offset;
                        player.size = count;
                        player.rendered = 0;
                        if (!playAt) playAt = now + cpuHz / outputRate;
                    } else {
                        reply(stream.channel, {{10, 7}, 5});
                    }
                }
                break;
            case 11:
                if (bytes >= 12)
                    stream.volume = std::min<uint32_t>(get(packet, 8), 0x3fff);
                break;
            default:
                break;
        }
    }

    void receiveChannel(uint8_t* shared, uint64_t now) {
        if (!get(shared, 10)) return;
        const unsigned channel = get(shared, 12);
        const unsigned bytes = get(shared, 14) * 2;
        const auto* packet = shared + layout.channelOutput;
        // A sound that has already ended may send its end as a header alone.
        if (bytes >= (sound && channel ? 2 : 4) && bytes <= 0xff6c) {
            if (channel == 0) {
                rms(packet, bytes);
            } else if (layout.palmAudio) {
                // Leave a second playback buffer in the mailbox until the current
                // one has been returned to the shared heap.
                if (channel < 15 && bytes >= 14 && get(packet, 2) == 6 && get(packet, 4) == 0 &&
                    playback[channel + 1].offset)
                    return;
                if (channel < 15 && bytes >= 8 && get(packet, 4) == 1) {
                    const auto command = get(packet, 2);
                    auto& pending = replies[capture.channel];
                    if ((command == 1 || command == 2 || command == 4) &&
                        pending.count && pending.words[1] == 6) {
                        const unsigned offset = uint32_t(pending.words[5]) << 16 | pending.words[6];
                        if (!recycle(shared, offset)) return;
                        pending.count = 0;
                    }
                }
                audio(shared, channel, packet, bytes, now);
            } else if (sound) {
                sound->receive(channel, packet, bytes, now);
                updateFreeChannels(shared);
            }
        }
        put(shared, 10, 0);
        irq = true;
    }

    void doorbell(uint8_t* shared, uint16_t data, uint16_t command, uint64_t now) {
        if (!ready || data != 0x0f00) return;
        if (command == 0x2000 || command == 0x2002 || command == 0x2001) {
            asleep = command != 0x2001;
            return;
        }
        if (command != layout.doorbell) return;
        receiveChannel(shared, now);
        if (sound) exchangeSoundMessages(shared, now);
        else exchangeMessages(shared);
        send(shared);
    }

    uint64_t deadline() const {
        return std::min({sound ? sound->deadline() : UINT64_MAX, playAt ? playAt : UINT64_MAX,
                         captureAt ? captureAt : UINT64_MAX, nextRequest});
    }

    void tick(uint8_t* shared, uint64_t now, bool dacOn, bool adcOn) {
        if (now >= nextRequest) {
            for (auto& player : playback) {
                if (!player.requestAt || now < player.requestAt) continue;
                const auto& play = player.stream;
                if (!player.size && player.offset && recycle(shared, player.offset)) {
                    player.offset = 0;
                    receiveChannel(shared, now);
                }
                if (!player.offset && play.running && !replies[play.channel].count) {
                    reply(play.channel, {{10, 7}, 5});
                    send(shared);
                }
                player.requestAt = play.running || player.offset ? now + uint64_t(cpuHz) * 256 / play.rate : 0;
            }
            updateRequestDeadline();
        }
        while (playAt && now >= playAt) {
            int left = 0, right = 0;
            bool audible = toneFrames != 0;
            for (auto& player : playback) {
                if (!player.size) continue;
                audible = true;
                const auto& play = player.stream;
                const unsigned step = play.channels * 2;
                const unsigned position = uint64_t(player.rendered++) * play.rate / outputRate * step;
                const auto* data = shared + sampleArea + player.offset + position;
                const auto scale = [&](uint16_t value) {
                    return int32_t(int16_t(value)) * int32_t(play.volume) / 0x3fff;
                };
                const int sample = scale(get(data, 0));
                left += sample;
                right += play.channels == 2 ? scale(get(data, 2)) : sample;
                if (uint64_t(player.rendered) * play.rate / outputRate * step + step > player.size) {
                    player.size = 0;
                    if (recycle(shared, player.offset)) {
                        player.offset = 0;
                        receiveChannel(shared, playAt);
                        if (!player.offset) {
                            reply(play.channel, {{10, 7}, 5});
                            send(shared);
                        }
                    } else if (!player.requestAt) {
                        player.requestAt = now + cpuHz / 1000;
                        updateRequestDeadline();
                    }
                }
            }
            if (!audible) {
                playAt = 0;
                playPhase = 0;
                break;
            }
            if (toneFrames) {
                const int phase = std::min(tonePhase, outputRate - tonePhase);
                const int tone = (phase * 4 - int(outputRate)) * int(toneVolume) / int(outputRate);
                left += tone;
                right += tone;
                tonePhase = (tonePhase + toneFrequency) % outputRate;
                --toneFrames;
            }
            if (queue && dacOn && !asleep) {
                const auto l = uint16_t(std::clamp(left, -32768, 32767));
                const auto r = uint16_t(std::clamp(right, -32768, 32767));
                audioQueueMark(queue, uint64_t(__uint128_t(playAt) * 1000000000 / cpuHz));
                audioQueuePush(queue, l | uint32_t(r) << 16);
            }
            playPhase += cpuHz % outputRate;
            playAt += cpuHz / outputRate + playPhase / outputRate;
            playPhase %= outputRate;
        }
        if (captureAt && now >= captureAt) {
            receiveChannel(shared, now);
            send(shared);
            if (!captureAt || now < captureAt) return;
            const unsigned bytes = captureFrames * capture.channels * 2;
            const unsigned offset = replies[capture.channel].count ? 0 : allocateCapture(shared, bytes);
            if (offset) {
                auto* data = shared + sampleArea + offset;
                for (unsigned i = 0; i < captureFrames; ++i) {
                    const uint16_t sample = input.pull && adcOn && !asleep && !microphoneFenced ?
                        input.pull(input.context, AudioInputRoute::internalMic, capture.rate, 1) : 0;
                    put(data, i * capture.channels * 2, sample);
                    if (capture.channels == 2) put(data, i * 4 + 2, sample);
                }
                reply(capture.channel, {{14, 6, 1, 0, uint16_t(bytes), uint16_t(offset >> 16),
                                        uint16_t(offset)}, 7});
                send(shared);
            }
            captureAt = now + uint64_t(cpuHz) * captureFrames / capture.rate;
        }
    }

    template <typename Helper>
    static void streamState(Helper& h, Stream& stream) {
        h.Do32(stream.rate).Do32(stream.channels).Do32(stream.volume)
            .Do16(stream.channel).DoBool(stream.running);
    }

    template <typename Helper>
    void state(Helper& h, uint32_t version) {
        h.DoBool(ready).DoBool(asleep).DoBool(irq).Do32(nodeCount);
        if (layout.deviceNode) h.Do32(deviceNode);
        if (version == 3) {
            Playback old;
            uint32_t oldCaptureSlot = 0;
            h.Do32(old.offset).Do32(old.size).Do32(old.rendered).Do32(playPhase).Do32(oldCaptureSlot)
                .Do64(playAt).Do64(captureAt).Do32(toneFrames).Do32(tonePhase)
                .Do32(toneFrequency).Do32(toneVolume);
            streamState(h, old.stream);
            streamState(h, capture);
            if (old.stream.channel < playback.size()) {
                if (!old.size) old.offset = 0;
                playback[old.stream.channel] = old;
            }
        } else {
            h.Do32(playPhase).Do64(playAt).Do64(captureAt).Do32(toneFrames).Do32(tonePhase)
                .Do32(toneFrequency).Do32(toneVolume);
            streamState(h, capture);
            for (auto& player : playback) {
                streamState(h, player.stream);
                h.Do32(player.offset).Do32(player.size).Do32(player.rendered).Do64(player.requestAt);
            }
        }
        for (auto& packet : replies) {
            h.Do16(packet.count);
            for (auto& word : packet.words) h.Do16(word);
        }
    }

    bool valid() const {
        const auto validStream = [](const Stream& s) {
            return s.rate >= 4000 && s.rate <= 48000 && (s.channels == 1 || s.channels == 2) &&
                   s.volume <= 0x3fff && s.channel < 16;
        };
        return playPhase < outputRate && tonePhase < outputRate && toneFrequency < outputRate / 2 &&
            toneVolume <= 8192 && validStream(capture) &&
            std::all_of(playback.begin(), playback.end(), [&](const auto& player) {
                const auto& play = player.stream;
                return validStream(play) && player.offset <= sampleBytes &&
                    player.size <= sampleBytes - player.offset &&
                    (!player.size || (playAt && (uint64_t(player.rendered) * play.rate / outputRate + 1) *
                                                play.channels * 2 <= player.size));
            }) && std::all_of(replies.begin(), replies.end(), [](const auto& p) {
                return p.count <= p.words.size();
            });
    }
};
