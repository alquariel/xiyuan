// Synthetic AfpPressureSample feeder for EGM PI path-correction tests.
//
// Publishes exactly the same DDS type, topic and QoS that the application's
// PressureSampleSubscriber expects, so the EGM tab can be exercised without a
// real pressure sensor:
//
//   type name : AfpPressureSample
//   topic     : afp.pressure.sample   (override with --topic)
//   domain    : 0                      (override with --domain)
//   QoS       : RELIABLE
//
// Examples
//   // constant 1.5 bar, 10 Hz, 30 s
//   egm_pressure_feeder --pattern constant --mean 1.5 --duration 30
//
//   // step from 1.5 to 2.5 after 3 s: z_corr must rise (mean > setpoint)
//   egm_pressure_feeder --pattern step --mean 1.5 --step 2.5 --step-at 3
//
//   // step down after 3 s: z_corr must go negative (press down)
//   egm_pressure_feeder --pattern step --mean 2.5 --step 1.5 --step-at 3
//
//   // stop publishing after 5 s: the sample goes stale, z_corr ramps to zero
//   egm_pressure_feeder --pattern constant --mean 2.5 --drop-at 5 --duration 15
//
//   // 0.3 bar sine around 1.8 bar, 5 s period
//   egm_pressure_feeder --pattern sine --mean 1.8 --amplitude 0.3 --period 5

#include "pressure/generated/PressureSample.hpp"
#include "pressure/generated/PressureSamplePubSubTypes.hpp"

#include <fastdds/dds/core/ReturnCode.hpp>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>

using eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT;
using eprosima::fastdds::dds::DomainParticipantFactory;
using eprosima::fastdds::dds::PARTICIPANT_QOS_DEFAULT;
using eprosima::fastdds::dds::PUBLISHER_QOS_DEFAULT;
using eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
using eprosima::fastdds::dds::RETCODE_OK;
using eprosima::fastdds::dds::TOPIC_QOS_DEFAULT;
using eprosima::fastdds::dds::TypeSupport;

namespace {

constexpr const char* kTypeName = "AfpPressureSample";
constexpr const char* kDefaultTopic = "afp.pressure.sample";

std::atomic<bool> g_stop{false};

void handleSignal(int) {
    g_stop = true;
}

struct Options {
    int domainId = 0;
    std::string topic = kDefaultTopic;
    double rateHz = 10.0;
    double durationS = 30.0;   // 0 = run until Ctrl+C
    std::string pattern = "constant";
    double mean = 1.5;
    double step = 2.5;
    double stepAtS = 3.0;
    double periodS = 4.0;
    double amplitude = 0.3;
    double dropAtS = 0.0;      // 0 = never drop
    double rawOffset = 0.0;
    std::uint64_t sequenceStart = 0;
};

void printUsage() {
    std::cout
        << "Usage: egm_pressure_feeder [options]\n"
        << "  --domain <id>        DDS domain id (default 0)\n"
        << "  --topic <name>       topic name (default " << kDefaultTopic << ")\n"
        << "  --rate <hz>          publish rate (default 10)\n"
        << "  --duration <s>       run time, 0 = forever (default 30)\n"
        << "  --pattern <name>     constant | step | sine | ramp (default constant)\n"
        << "  --mean <value>       base pressure (default 1.5)\n"
        << "  --step <value>       second level for step/ramp (default 2.5)\n"
        << "  --step-at <s>        pattern start time (default 3)\n"
        << "  --period <s>         sine period (default 4)\n"
        << "  --amplitude <value>  sine amplitude (default 0.3)\n"
        << "  --drop-at <s>        stop publishing at this time, 0 = never (default 0)\n"
        << "  --raw-offset <value> raw_value = mean_value + offset (default 0)\n"
        << "  --sequence-start <n> first sample_sequence (default 0)\n";
}

bool takeValue(int argc, char** argv, int& i, const char* name, std::string& out) {
    if (i + 1 >= argc) {
        std::cerr << "Missing value for " << name << "\n";
        return false;
    }
    out = argv[++i];
    return true;
}

bool parseOptions(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        std::string value;
        if (arg == "--help" || arg == "-h") {
            printUsage();
            std::exit(0);
        } else if (arg == "--domain") {
            if (!takeValue(argc, argv, i, "--domain", value)) return false;
            options.domainId = std::atoi(value.c_str());
        } else if (arg == "--topic") {
            if (!takeValue(argc, argv, i, "--topic", value)) return false;
            options.topic = value;
        } else if (arg == "--rate") {
            if (!takeValue(argc, argv, i, "--rate", value)) return false;
            options.rateHz = std::atof(value.c_str());
        } else if (arg == "--duration") {
            if (!takeValue(argc, argv, i, "--duration", value)) return false;
            options.durationS = std::atof(value.c_str());
        } else if (arg == "--pattern") {
            if (!takeValue(argc, argv, i, "--pattern", value)) return false;
            options.pattern = value;
        } else if (arg == "--mean") {
            if (!takeValue(argc, argv, i, "--mean", value)) return false;
            options.mean = std::atof(value.c_str());
        } else if (arg == "--step") {
            if (!takeValue(argc, argv, i, "--step", value)) return false;
            options.step = std::atof(value.c_str());
        } else if (arg == "--step-at") {
            if (!takeValue(argc, argv, i, "--step-at", value)) return false;
            options.stepAtS = std::atof(value.c_str());
        } else if (arg == "--period") {
            if (!takeValue(argc, argv, i, "--period", value)) return false;
            options.periodS = std::atof(value.c_str());
        } else if (arg == "--amplitude") {
            if (!takeValue(argc, argv, i, "--amplitude", value)) return false;
            options.amplitude = std::atof(value.c_str());
        } else if (arg == "--drop-at") {
            if (!takeValue(argc, argv, i, "--drop-at", value)) return false;
            options.dropAtS = std::atof(value.c_str());
        } else if (arg == "--raw-offset") {
            if (!takeValue(argc, argv, i, "--raw-offset", value)) return false;
            options.rawOffset = std::atof(value.c_str());
        } else if (arg == "--sequence-start") {
            if (!takeValue(argc, argv, i, "--sequence-start", value)) return false;
            options.sequenceStart = std::strtoull(value.c_str(), nullptr, 10);
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            printUsage();
            return false;
        }
    }

    if (options.rateHz <= 0.0) {
        std::cerr << "--rate must be positive\n";
        return false;
    }
    if (options.durationS < 0.0) {
        std::cerr << "--duration must be >= 0\n";
        return false;
    }
    if (options.pattern != "constant" && options.pattern != "step" &&
        options.pattern != "sine" && options.pattern != "ramp") {
        std::cerr << "Unknown pattern: " << options.pattern << "\n";
        return false;
    }
    return true;
}

std::uint64_t nowMs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

double patternValue(const Options& options, double t) {
    if (options.pattern == "step") {
        return (t < options.stepAtS) ? options.mean : options.step;
    }
    if (options.pattern == "sine") {
        const double period = options.periodS > 0.0 ? options.periodS : 1.0;
        return options.mean + options.amplitude * std::sin(2.0 * 3.14159265358979323846 * t / period);
    }
    if (options.pattern == "ramp") {
        // Linear from mean to step over 5 s, starting at step-at.
        double ratio = (t - options.stepAtS) / 5.0;
        if (ratio < 0.0) ratio = 0.0;
        if (ratio > 1.0) ratio = 1.0;
        return options.mean + (options.step - options.mean) * ratio;
    }
    return options.mean;
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parseOptions(argc, argv, options)) {
        return 1;
    }

    std::signal(SIGINT, handleSignal);

    auto* factory = DomainParticipantFactory::get_instance();
    auto* participant = factory->create_participant(options.domainId, PARTICIPANT_QOS_DEFAULT);
    if (participant == nullptr) {
        std::cerr << "Could not create DDS participant in domain " << options.domainId << "\n";
        return 1;
    }

    TypeSupport typeSupport(new AfpPressureSamplePubSubType());
    if (typeSupport.register_type(participant, kTypeName) != RETCODE_OK) {
        std::cerr << "Could not register " << kTypeName << "\n";
        factory->delete_participant(participant);
        return 1;
    }

    auto* publisher = participant->create_publisher(PUBLISHER_QOS_DEFAULT, nullptr);
    if (publisher == nullptr) {
        std::cerr << "Could not create DDS publisher\n";
        factory->delete_participant(participant);
        return 1;
    }

    auto* topic = participant->create_topic(options.topic, kTypeName, TOPIC_QOS_DEFAULT);
    if (topic == nullptr) {
        std::cerr << "Could not create DDS topic '" << options.topic << "'\n";
        factory->delete_participant(participant);
        return 1;
    }

    auto writerQos = DATAWRITER_QOS_DEFAULT;
    writerQos.reliability().kind = RELIABLE_RELIABILITY_QOS;
    // Plain UDP is enough for the 10 Hz pressure stream. Disabling data
    // sharing keeps the tool working when shared memory is unavailable
    // (restricted terminals, remote sessions).
    writerQos.data_sharing().off();
    auto* writer = publisher->create_datawriter(topic, writerQos, nullptr);
    if (writer == nullptr) {
        std::cerr << "Could not create DDS data writer\n";
        factory->delete_participant(participant);
        return 1;
    }

    std::cout << "publishing AfpPressureSample on domain " << options.domainId
              << ", topic '" << options.topic << "', pattern '" << options.pattern
              << "', " << options.rateHz << " Hz\n";

    const auto start = std::chrono::steady_clock::now();
    const auto period = std::chrono::duration<double>(1.0 / options.rateHz);
    auto next = start;
    std::uint64_t sequence = options.sequenceStart;
    int published = 0;
    int lastReportedSecond = -1;

    while (!g_stop) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (options.durationS > 0.0 && t >= options.durationS) {
            break;
        }

        const bool dropped = options.dropAtS > 0.0 && t >= options.dropAtS;
        if (!dropped) {
            const double mean = patternValue(options, t);

            AfpPressureSample sample;
            sample.timestamp_ms(nowMs());
            sample.sample_sequence(sequence++);
            sample.raw_value(mean + options.rawOffset);
            sample.mean_value(mean);
            sample.variance_value(options.pattern == "sine" ? 0.5 * options.amplitude * options.amplitude : 0.0);
            sample.standard_deviation_value(
                options.pattern == "sine" ? std::abs(options.amplitude) / std::sqrt(2.0) : 0.0);
            sample.peak_value(mean + std::abs(options.amplitude));
            sample.window_ready(true);
            sample.sensor_running(true);

            if (writer->write(&sample) != RETCODE_OK) {
                std::cerr << "Fast DDS write failed\n";
                break;
            }
            ++published;

            const int second = static_cast<int>(t);
            if (second != lastReportedSecond) {
                lastReportedSecond = second;
                std::cout << "t=" << std::fixed << std::setprecision(1) << t << "s"
                          << " seq=" << sample.sample_sequence()
                          << " mean=" << std::setprecision(3) << mean << "\n";
            }
        }

        next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(period);
        std::this_thread::sleep_until(next);
    }

    std::cout << "stopped after " << published << " samples\n";

    publisher->delete_datawriter(writer);
    participant->delete_publisher(publisher);
    participant->delete_topic(topic);
    factory->delete_participant(participant);
    return 0;
}
