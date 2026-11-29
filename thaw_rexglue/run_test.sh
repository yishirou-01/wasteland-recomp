#!/bin/bash
export LD_LIBRARY_PATH=/mnt/Almacenamiento/juegos/THAW/thaw_rexglue/build:/mnt/Almacenamiento/juegos/THAW/rexglue_sdk/linux-amd64/lib
export DISPLAY=:0
export SDL_VIDEODRIVER=x11
cd /mnt/Almacenamiento/juegos/THAW/thaw_rexglue/build

./thaw --game_data_root=/mnt/Almacenamiento/juegos/THAW/extracted_iso --gpu_plugin=xenos --mnk_mode=true --log_file=thaw_live.log --log_level=info &
GAME_PID=$!

echo "Game started with PID $GAME_PID, waiting 6s..."
sleep 6
ffmpeg -y -f x11grab -video_size 1920x1080 -i :0 -vframes 1 -update 1 /home/cristian/.gemini/antigravity/brain/37b92b83-6e52-4bbb-b700-b1820fc25333/thaw_vulkan_x11_6s.png 2>/dev/null

echo "Waiting another 6s..."
sleep 6
ffmpeg -y -f x11grab -video_size 1920x1080 -i :0 -vframes 1 -update 1 /home/cristian/.gemini/antigravity/brain/37b92b83-6e52-4bbb-b700-b1820fc25333/thaw_vulkan_x11_12s.png 2>/dev/null

kill -TERM $GAME_PID 2>/dev/null
wait $GAME_PID 2>/dev/null
echo "Done!"
