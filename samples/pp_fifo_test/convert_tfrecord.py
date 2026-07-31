#!/usr/bin/env python3
import tensorflow as tf
import os

tfrecord_path = "/home/user008/zephyr/samples/kws_mic/speech_commands-test.tfrecord-00000-of-00004"
out_path = "/home/user008/zephyr/samples/pp_fifo_test/speech_commands_10.h"

raw_dataset = tf.data.TFRecordDataset(tfrecord_path)
labels = []
audios = []

for raw_record in raw_dataset.take(10):
    example = tf.train.Example()
    example.ParseFromString(raw_record.numpy())
    label = example.features.feature['label'].int64_list.value[0]
    audio = list(example.features.feature['audio'].int64_list.value)
    labels.append(label)
    audios.append(audio)

n_samples = len(audios)
audio_len = len(audios[0])

with open(out_path, 'w') as f:
    f.write('/* Auto-generated from Speech Commands test set (10 samples) */\n')
    f.write('#ifndef SPEECH_COMMANDS_10_H\n')
    f.write('#define SPEECH_COMMANDS_10_H\n\n')
    f.write('#include <stdint.h>\n\n')
    f.write('#define KWS_NUM_SAMPLES %d\n' % n_samples)
    f.write('#define KWS_AUDIO_LEN   %d\n\n' % audio_len)

    f.write('static const int32_t kws_labels[%d] = {\n' % n_samples)
    for lbl in labels:
        f.write('    %d,\n' % lbl)
    f.write('};\n\n')

    f.write('static const int16_t kws_audio[%d][%d] = {\n' % (n_samples, audio_len))
    for i, audio in enumerate(audios):
        f.write('    /* sample %d, label=%d */\n' % (i, labels[i]))
        f.write('    {\n')
        for j in range(0, audio_len, 20):
            chunk = audio[j:j + 20]
            line = ', '.join(str(v) for v in chunk)
            f.write('        %s,\n' % line)
        f.write('    },\n')
    f.write('};\n\n')
    f.write('#endif /* SPEECH_COMMANDS_10_H */\n')

print('Generated: ' + out_path)
print('Samples: %d, Audio length: %d' % (n_samples, audio_len))
print('Labels: ' + str(labels))
size = os.path.getsize(out_path)
print('File size: %d bytes (%.1f KB)' % (size, size / 1024))
