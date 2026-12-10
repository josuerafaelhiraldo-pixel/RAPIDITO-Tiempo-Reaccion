# RAPIDITO - version ESP-IDF (lenguaje C)

## Requisitos
1. Visual Studio Code.
2. Extension "ESP-IDF" (de Espressif). Al instalarla, elegir ESP-IDF v5.x.

## Compilar y cargar
1. Abrir la carpeta `firmware` en VS Code.
2. Elegir el chip `esp32` y el puerto COM de la placa.
3. Usar "Build, Flash and Monitor".

Desde la terminal de ESP-IDF:

    idf.py set-target esp32
    idf.py build
    idf.py -p COM3 flash monitor

(cambiar COM3 por el puerto de la placa)
